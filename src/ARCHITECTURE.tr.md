# tsunagi-core mimarisi

Tsunagi, Ansekai'nin `io_uring` ağ ve dosya motorudur (Ansekai oyun backend platformudur; HTTP, room'lar, plugin'ler ve oyun mantığı orada durur, burada değil). Bu modül kütüphanenin kendisidir: `include/tsunagi/` (genel header'lar), `src/` (kaynaklar) ve `CMakeLists.txt`. Fonksiyon fonksiyon anlatım [part-1](../guide/tr/tsunagi-core/part-1.md) ve [part-2](../guide/tr/tsunagi-core/part-2.md) içindedir; dizin [README](../guide/tr/tsunagi-core/README.md) dosyasıdır. İngilizce sürüm: [ARCHITECTURE.md](ARCHITECTURE.md). Testlerin kendi dosyası var: [tests/ARCHITECTURE.tr.md](../tests/ARCHITECTURE.tr.md).

Kelimeler: **SQE**, çekirdeğin gönderim ring'ine konan istektir. **CQE**, tamamlanma ring'inden gelen cevaptır. **Loop**, bir ring'i olan bir thread'dir. **Operation (operasyon)**, çekirdeği bekleyen bir iştir.

## 1. Parçalar ve birbirleriyle konuşmaları

```
 kullanıcı kodu (Loop'uyla aynı thread)
   |
   |  tcp::Listener   tcp::Stream     udp::UdpSocket    fs::File / fs::remove...   Timer
   |  (accept)        (recv, write,   (recv, send_to)   (read, write, sync)        (after, every)
   |                   send_file)
   |      |               |                 |                 |                      |
   |  AcceptOperation  RecvOperation   RecvOperation     FileOperation          TimerOperation
   |                   WriteOperation  SendOperation
   |      \______________|_________________|_________________|______________________/
   |                                  Operation (arm, stop, complete)
   |                                  BufferOperation (recv tarafı: park etme)
   |                                  Completion (taban: complete(res, flags))
   v                                        |
  Loop  ---- get_sqe / cancel / close_fd / close_fixed / retire / release ---->  io_uring ring
   |-- BufferRing  (sağlanan alma buffer'ları)  <- PageMemory (mmap, huge page)
   |-- WritePool   (giden bellek yuvaları)      <- PageMemory
   |-- Waker + eventfd  (post() için uyandırma)
   `-- tick'ler (next_ticks_), retired_ haritası, pending_ sayacı
```

- `Loop` soketleri bilmez. Soketler Loop'u bilir. Bir soket sınıfı (`Stream`, `Listener`, `UdpSocket`) bir FD'ye sahiptir ve operasyonlarını ihtiyaç olunca yaratır.
- Çekirdeğe giden her iş bir `Operation`'dır. SQE'nin `user_data` alanı Completion'ın adresidir, bu yüzden `Loop::reap` onun `complete` fonksiyonunu çağırabilir.
- `WriteBudget`, `WriteOperation` (TCP) ve `SendOperation` (UDP) içindeki küçük bir sayaçtır.
- Alınan veri bir `Buffer`'dır (RAII, yok olunca `BufferRing`'e döner). Gönderilen veri bir `WriteBuffer`'dır (RAII, `WritePool`'a döner) ya da çağıranın kendi belleğidir.
- Genel şemsiye header: `tsunagi/tsunagi.hpp`. Build: statik kütüphane `tsunagi`, her `src/*.cpp` derlenir (glob), `liburing` PUBLIC bağlanır, C++23 PUBLIC.

## 2. Ana veri akışları

### 2.1 Bir Loop'un başlaması

```
Loop::Loop(options)
  sched_setaffinity (cpu >= 0 ise)
  ring bayrakları: SINGLE_ISSUER | SUBMIT_ALL | CQSIZE (CQ = 4 x SQ)
              Sqpoll -> SQPOLL + idle 1000 ms        yoksa DEFER_TASKRUN | TASKRUN_FLAG
  io_uring_queue_init_params
  try { ring fd kaydı; (Fixed files) seyrek dosya tablosu; (BusyPoll) napi kaydı;
        BufferRing; WritePool; (registered_buffers) 2 bölge kaydı (0 = alma, 1 = yazma);
        eventfd; waker.arm() }
  catch { sırayla serbest bırak: eventfd, yazma havuzu, buffer'lar, ring; yeniden fırlat }
```

### 2.2 Kabul et, al, cevapla (TCP)

```
Listener::listen -> soket, seçenekler, bind, listen          (std::system_error fırlatır)
listener.on_accept(cb) -> AcceptOperation.arm()  --SQE-->  çekirdek
 çekirdek kabul eder -> CQE -> Loop::reap -> Completion::complete -> AcceptOperation::finish
    -> Stream(loop, fd ya da direct slot) -> cb(Stream)
stream.on_recv(cb2) -> RecvOperation.arm()                 (multishot, buffer grubu)
 bayt gelir -> çekirdek BufferRing'den bir buffer seçer -> CQE (buffer id'si flags içinde)
    -> RecvOperation::finish -> BufferRing::take -> cb2(Buffer)
 kullanıcı Buffer'ı yok eder -> BufferRing::release -> provide(id) ile çekirdeğe geri
                                + park eden bir operasyon varsa resume()
stream.write(Buffer | WriteBuffer | string_view, cb, mode)
    -> WriteOperation::enqueue: push_back, budget.add, boştaysa arm()
    -> prepare(): sadece ÖNDEKİ öge için SQE (sıra korunur)
    -> finish() -> advance(): biten ögeleri çıkar, budget.remove, tekrar arm, callback'leri çağır, sonra drain callback'i
```

### 2.3 Bir şeyi durdurmak

```
~Stream / close() / ~Timer ...
  Operation::stop(std::unique_ptr<Operation>)
     iptal edildi diye işaretle -> Loop::cancel (SQE: cancel)  -> Loop::retire (retired_[adres] = nesne)
  çekirdek son CQE'yi yollar (çoğu zaman -ECANCELED)
  Operation::complete -> discard(res, flags)   (buffer'ı geri ver, kapanması gerekeni kapat)
                      -> Loop::release         (nesne serbest kalır)
FD ring üzerinden kapatılır (Loop::close_fd / close_fixed), böylece önceki kuyruktaki işlerden sonra kapanır.
```

### 2.4 Başka thread'den post()

```
diğer thread:  post(fn): posted_mutex_ kilitle; posted_.push_back(fn); write(eventfd, 1); kilidi aç
loop thread'i: Waker CQE'si (eventfd okuması) -> Waker::complete: kilitle, posted_'i next_ticks_'e taşı, kilidi aç, tekrar arm
               sonraki wait(): run_ticks() fn'i çalıştırır
```

### 2.5 run()'ın bir turu

```
run(): while (running_ && (has_work() || !next_ticks_.empty())) wait()
wait(): run_ticks()  (sadece bu çağrıdan önce kuyruğa girmiş tick'ler)
        wait_nr = 1 sadece tick yoksa, iş varsa ve durdurulmuyorsa
        io_uring_submit_and_wait(wait_nr)   (EINTR, EAGAIN, EBUSY yok sayılır, diğerleri fırlatır)
        reap(): her CQE için: önce cqe_seen; F_MORE yoksa pending_--; complete(res, flags)
has_work() = pending_ > 1   (Waker her zaman bir bekleyen SQE'dir)
```

## 3. Durum ve nerede durduğu

- Her şey bellektedir. Veritabanı yok, ayar dosyası yok, Tsunagi'nin kendi başına yazdığı dosya yok (sadece çağıranın `fs::File` ile istediği dosya işlerini yapar).
- Loop başına: `options_`, ring, `pending_`, `next_ticks_`, `retired_` (canlı tutulan operasyonlar), `buffers_` (BufferRing, varsayılan 4 KiB'lik 256 buffer), `write_pool_` (varsayılan 4 KiB x 256, 64 KiB x 32, 1 MiB x 4), `wake_fd_`, `posted_` ve `posted_mutex_`.
- Stream başına: FD (ya da direct slot), en fazla bir `RecvOperation`, en fazla bir `WriteOperation` (ilk yazmada yaratılır), yazma bütçesi.
- UdpSocket başına: bir `RecvOperation`, bir `SendOperation`, bütçe. File başına: bekleyen `FileOperation`'ları tutan bir `State` nesnesi.
- Önemli çekirdek durumu: kilitli bellek (`ulimit -l`, `registered_buffers` açıkken kullanılır), açık FD'ler, huge page havuzu (`HugePageMode`), `net.core.somaxconn` (backlog'u sınırlar).
- Callback'e kadar yaşaması gereken bellek: `write`, `send_to`, `File::read`, `File::write(string_view)` çağrılarına verdiğin `string_view`.

## 4. Thread'ler ve kilitler

- Bir Loop = bir thread. Bir Loop'tan yapılan nesneler (Stream, Listener, UdpSocket, Timer, File) sadece o thread'de kullanılır. Kilit yok.
- Tek mutex `Loop::posted_mutex_`'tir. `posted_`'i korur. `post`, eventfd'ye yazarken de onu tutar, bilerek: kilit açılınca Loop fonksiyonu çalıştırabilir ve bekleyen biri Loop'u yok edebilir, bu yüzden `post` kilit açıldıktan sonra Loop'a dokunmamalı.
- `Loop::stop` thread güvenli değildir; başka thread'den `post([&]{ loop.stop(); })` kullan.
- `IORING_SETUP_SINGLE_ISSUER`, ring'e sadece yaratan thread'in gönderebileceği anlamına gelir. Loop'un kurucu thread'e bağlı olmasının nedeni budur.
- Çok çekirdek: her thread'de bir Loop çalıştır. `PortMode::Shared` (`SO_REUSEPORT`) her Loop'un aynı portu dinlemesini sağlar. Bir bağlantı kendi Loop'unda kalır.
- Bir `File`, iki Loop tarafından kullanılabilir (test `two_loops_share_one_file`). (unclear: paylaşılan bir File'da hangi thread'in neyi çağırabileceğinin tam kuralı; güvenmeden önce `src/fs/file.cpp` oku.)
- Bir callback, kendisini çağıran nesneyi yok edebilir (stream, soket, timer, file). Bu yüzden `advance`, `advance_file`, `fail` ve `deliver` önce kendi hesaplarını bitirir, sonra callback'i çağırır ve ondan sonra hiçbir şeye dokunmaz.

## 5. Nasıl bozulur ve nasıl toparlanır

| Durum | Ne olur |
|---|---|
| `io_uring` başlamaz, kötü seçenek, yetersiz kilitli bellek | `Loop::Loop` `std::system_error` fırlatır; catch bloğu sırayla serbest bırakır ve yeniden fırlatır. |
| `Listener::listen`, `UdpSocket::bind`, yanlış çağrılar (iki kez `on_recv`, kapalı stream'e yazma, `BufferMode::Incremental` ile multishot UDP) | `std::system_error` fırlatır (örneğin `EALREADY`, `ENOTSUP`). |
| Sonradan bir iş bozulur (karşı taraf reset, `EPIPE`, bozuk dosya) | Callback bir hata sonucu alır. |
| TCP yazma hatası | `fail()` tüm kuyruğu reddeder (akışın sırası devam edemez). UDP hataları paket başınadır; sonraki gönderim yine çalışır. |
| SQ dolu | `get_sqe` yer açmak için submit eder; `Sqpoll`'da `io_uring_sqring_wait` ile bekler; yoksa `EBUSY` fırlatır. |
| Accept'te descriptor bitti (`EMFILE`, `ENFILE`, `ENOBUFS`, `ENOMEM`) | `AcceptOperation` `kRetryDelay` (100 ms) bekler ve kendiliğinden tekrar dener. |
| Multishot modunda UDP recv hatası | Callback hatayı alır, `RecvOperation` `kRetryDelay` (100 ms) sonra yeniden arm edilir. Bu sırada gelen paketler sokette bekler. |
| Boş alma buffer'ı yok | Recv operasyonu park eder (`BufferOperation::wait_for_buffer`), bir `Buffer` yok olunca devam eder. |
| Yazma havuzu ve heap taşma sınırı (varsayılan 64 MiB) dolu | `Loop::allocate` `std::nullopt` döner. |
| Callback exception fırlatır | Exception `Loop::wait()` içinden ve böylece `run()` içinden çıkar (anlatılan kodda `reap` içinde catch yok). CQE zaten görüldü diye işaretlenmişti, bu yüzden iki kez dağıtılmaz. |
| Çekirdek isteği tutarken nesne yok edilir | Durdurulur: cancel, retire, son CQE, discard, release. |
| Loop, retire edilmiş operasyonlarla yok edilir | Yıkıcı kuyruktaki close'ları submit eder, `retired_`'ı temizler, havuzu, buffer'ları ve ring'i bu sırayla serbest bırakır. |
| Zero copy gönderim sırasında close | FD bilerek RST ile kapatılır (`close_fixed(reset)` ile `SO_LINGER {1, 0}`), çünkü soket sayfaları hâlâ tutuyor. |
| `buffer_count` ikinin kuvveti değil | (unclear: bu kodda kontrol yok; çekirdek ring kuralı ikinin kuvveti olmasını ister.) |

## 6. Güvenlik sınırları

- Tsunagi'de kimlik doğrulama, TLS ve ayrıştırma (parsing) yoktur. Ham bayt taşır. Bunun üstündeki her şey (TLS, HTTP, protokol ayrıştırma, kullanıcı başı sınırlar) Ansekai'nin işidir.
- Neye güvenir: çekirdeğe. `Address(const sockaddr*, socklen_t)` ailesini kontrol etmez. Bir `Buffer`'ın verisi karşı tarafın yolladığı şeydir; kod ona bakmaz.
- Neyi kontrol eder: kendi belleğinin uzunluk ve sahipliğini. `WriteBuffer::append` sığmayan veriyi reddeder. `contains` bir view'in havuzda ya da ring'de olup olmadığına bakar. UDP, paket buffer'dan büyükse `truncated` bildirir.
- Kötü bir karşı tarafa karşı kaynak sınırları: yazma bütçesi (`writable()`, `on_drain`, varsayılan 1 MiB üst ve 256 KiB alt) çağıranın yavaş bir tarafa yazmayı durdurmasını sağlar; `pause_recv` baytları çekirdekte bırakır, böylece TCP göndereni yavaşlatır; havuzun taşma sınırı sınırsız bellek büyümesini durdurur; dinleme `backlog`'u (varsayılan 4096) bekleyen bağlantıları sınırlar.
- Tsunagi'nin sınırlamadıkları: kaç stream olduğu, bir alma buffer'ının ne kadar tutulabileceği, bir tarafın ne kadar sessiz kalabileceği. Keep-alive vardır ama `KeepAliveMode::On` olmadıkça kapalıdır.
- FD güvenliği: FD, önceki operasyonlardan sonra ring üzerinden kapatılır, böylece yeniden kullanılan bir numaraya eski kuyruktaki bir operasyon vurmaz.
- `send_file(path)` boyutu başta bir kez okur.

## 7. Performans sınırları

| Ayar | Varsayılan | Not |
|---|---|---|
| `entries` | 4096 | SQ boyutu; multishot daha çok CQE ürettiği için CQ 4 kat büyüktür |
| `buffer_count` x `buffer_size` | 256 x 4 KiB | Loop başına alma buffer'ları; tutulan bir `Buffer` bir yuva kullanır |
| yazma havuzu | 256 x 4 KiB, 32 x 64 KiB, 4 x 1 MiB | `write_overflow_limit` 64 MiB'a kadar heap yedeği |
| `fixed_files` | 65536 | direct descriptor tablosu, sadece `FileMode::Fixed` ile |
| `busy_poll_us` | 50 | sadece `NapiMode::BusyPoll` ile |
| `kMaxCoalesced` | 64 | tek coalesced `sendmsg` içindeki yazma sayısı |
| `kPipeSize` | 1 MiB | `send_file` adım boyutu |
| `kMaxStep` | 0x7ffff000 bayt | tek bir okuma, yazma ya da göndermenin en fazla bayt sayısı; daha uzun bir çağrı birkaç adımda yapılır |
| yazma bütçesi | 1 MiB üst / 256 KiB alt | |
| huge page boyutu | 2 MiB | boyutlar buna yukarı yuvarlanır |

- `Sqpoll` bir çekirdek thread'ini ve bir CPU'yu sürekli meşgul eder; `DEFER_TASKRUN` ile birleştirilemez.
- `registered_buffers` belleği sabitler; iki bölge de `ulimit -l` sınırına sayılır. Onsuz `ZctxFixed` sabit gönderimleri kullanamaz.
- Bir Loop bir thread'dir. Daha çok verim için daha çok Loop gerekir.

## 8. Nasıl test edilir

Testler `Tsunagi/tests/` içindedir (bkz. [tests/ARCHITECTURE.tr.md](../tests/ARCHITECTURE.tr.md)). Ring'ler `ulimit -l` sınırını paylaştığı için tek tek çalışırlar (`RUN_SERIAL`).

| Alan | Test dosyası |
|---|---|
| Loop: run, tick, dağıtım, stop, `post`, thread kuralı, sabitleme, SQPOLL | `tests/core/loop_test.cpp` |
| Buffer ring, huge page modları, incremental buffer'lar | `tests/core/buffer_test.cpp` |
| Timer | `tests/core/timer_test.cpp` |
| WritePool, WriteBuffer | `tests/core/write_pool_test.cpp` |
| Address, Socket, portlar, bind adresleri | `tests/net/socket_test.cpp` |
| Listener, accept, backlog, keep-alive, IPv6 | `tests/net/listener_test.cpp` |
| Stream: alma, yazma sırası, zero copy, coalesce, shutdown, sınırlar, pause | `tests/net/stream_test.cpp` |
| `send_file` | `tests/net/file_test.cpp` |
| UDP | `tests/net/udp_test.cpp` |
| Motor seçeneklerinin 32 birleşimi | `tests/net/modes_test.cpp` |
| `fs::File` ve yol çağrıları | `tests/fs/fs_test.cpp` |

Build klasöründe `ctest` çalıştır ya da tek bir çalıştırılabilir dosyayı isim filtresiyle çalıştır. CMake seçeneği `TSUNAGI_SANITIZE`, ASan ve UBSan ile derler; yarış ve ömür testleri için kullan.

## 9. Nasıl eklenir ya da değiştirilir

1. **Yeni Loop seçeneği.** Alanı (ve varsayılan sabiti) `core/options.hpp` içindeki `LoopOptions`'a ekle. `Loop::Loop` içinde oku. Kurulum bozulabilirse try bloğunun içine koy ve hem catch bloğunda hem `Loop::~Loop` içinde aynı sırayla serbest bırak. Trafiği etkiliyorsa `tests/net/modes_test.cpp`'ye bir durum ekle.
2. **Yeni operasyon türü.** `detail::Operation`'dan (ya da sağlanan buffer ile alma için `BufferOperation`'dan) türet. `prepare`, `finish`, `discard` yaz. `arm()` çağır. Callback için `CallbackOperation<YourOp, Result>` kullan. Sahibinin yıkıcısından `Operation::stop` ile durdur. Yeni `.cpp` için CMake'e dokunma; CMake'i yeniden çalıştır.
3. **Yeni timer davranışı.** `TimerMode`'a bir değer ekle ve `TimerOperation::finish` içinde işle.
4. **Yeni yazma boyut sınıfı.** Sabitleri `options.hpp`'ye, sayıyı `LoopOptions`'a ekle, sonra `region_size`'a ve `WritePool` yapıcısındaki `classes_` ve `counts` listelerine. Küçükten büyüğe sırada tut.
5. **Yeni dosya çağrısı.** Bir `Kind` ve `FileOperation::prepare` içinde bir case ekle, `FileOperation::finish` içinde sonucu çöz, `start_path` kullanan `tsunagi::fs::remove` gibi bir genel fonksiyon ekle, `fs/file.hpp` içinde bildir.
6. **Yeni yazma modu.** `net/socket.hpp` içindeki `WriteMode`'a ekle; `WriteOperation::prepare` ve `SendOperation::prepare` içinde case ekle; `zero_copy_in_flight`'ı ve iki `finish` fonksiyonunu kontrol et.
7. **Yeni listener ya da UDP seçeneği.** Alanı `ListenOptions` ya da `BindOptions`'a ekle ve `Listener::open` ya da `UdpSocket::open` içine bir `set_option` satırı koy.
8. **Yeni TCP kuyruk öge türü.** `Kind` ve `PendingWrite`'ı genişlet, `shutdown` gibi bir sarmalayıcı, `prepare` içinde bir case, `finish` ve `advance` içinde işleme ekle; `fail` ve yıkıcının sahip olduğu şeyi serbest bıraktığından emin ol.
9. **Thread güvenli giriş noktası.** Kilit ekleme. İşi loop thread'inde yapan bir fonksiyonla `post` çağır.
10. Bir test ekle ve dokunulan reponun `CHANGELOG.md` dosyasında Unreleased altına bir satır ekle (proje kuralı). Sormadan sürüm yükseltme.
