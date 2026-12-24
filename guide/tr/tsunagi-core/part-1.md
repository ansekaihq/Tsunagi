# tsunagi-core — bölüm 1: build dosyası, tüm public header'lar ve core kaynak dosyaları

## Bu bölüm nedir

Tsunagi, Ansekai projesinin ağ motorudur (Ansekai oyun backend'idir; ana sunucusu, node'ları, odaları, plugin'leri vb. vardır, ama bunların hepsi başka repo/modüllerde durur). Tsunagi'nin kendisi oyunlar hakkında hiçbir şey bilmez. Linux `io_uring` üzerine kurulu bir C++23 statik kütüphanesidir. `io_uring` bir Linux çekirdek özelliğidir: istekleri (SQE, "submission queue entries", gönderim kuyruğu girdileri) tek bir kuyruğa koyarsınız, çekirdek işi yapar ve cevapları (CQE, "completion queue entries", tamamlanma kuyruğu girdileri) başka bir kuyruğa koyar. Tsunagi bunu sarmalar; böylece kullanıcı TCP, UDP ve dosya işlerini callback'lerle (geri çağrı fonksiyonları) yapabilir.

Bu bölüm şunları içerir: kütüphaneyi derleyen `CMakeLists.txt`, `include/tsunagi/` altındaki her public header (core, fs, net, tcp, udp ve şemsiye header `tsunagi.hpp`) ve `core` klasöründeki `.cpp` dosyaları (`write_pool.cpp` hariç; o dosya bu bölümde değildir, sınıfı `WritePool` ise burada anlatılan `write_pool.hpp` içinde bildirilir). `src/fs`, `src/net`, `src/net/tcp`, `src/net/udp` içindeki `.cpp` dosyaları da bu bölümde değildir; bu yüzden fs/net header'ları için bu rehber yalnızca header'ın bildirdiğini ve vaat ettiğini anlatır. Davranış bu `.cpp` dosyalarına bağlıysa "(unclear: ...)" yazar.

Kalbi `Loop`'tur: bir thread bir `Loop`'a sahiptir, Loop da bir `io_uring` ring'ine sahiptir. Geri kalan her şey (soketler, timer'lar, dosyalar) bir Loop'un ring'ine SQE koyan "operasyonlar" (operation) oluşturur ve CQE geldiğinde çağrılır.

## Baştan sona nasıl çalışır

```
user code (thread T)
   |  Loop loop(options)         -> io_uring_queue_init_params, BufferRing, WritePool, eventfd + Waker
   |  Stream/Listener/UdpSocket/Timer/File  create an Operation subclass
   |  operation.arm()            -> Loop::get_sqe(this)  (the SQE's user_data = the operation's address)
   |                                prepare(sqe) fills it
   |  loop.run()                 -> while (has_work or ticks): wait()
   |        wait(): run_ticks(); io_uring_submit_and_wait(); reap()
   |        reap(): for each CQE -> Completion::complete(res, flags)
   |                  Operation::complete -> finish(res, flags)  (or discard() if stopped)
   |                       finish decodes the result -> deliver(result) -> user callback
   v
other threads: loop.post(fn)  -> push into posted_, write eventfd -> Waker CQE -> fn moves to next_ticks_
```

Veri alma: baytlar geldiğinde çekirdek `BufferRing` içinden boş bir buffer seçer ("provided buffers", çekirdeğe önceden verilmiş buffer'lar); CQE hangi buffer olduğunu söyler (id, flags içindedir). `BufferRing::take` onu bir `Buffer` nesnesine sarar. Kullanıcı `Buffer`'ı yok ettiğinde `BufferRing::release` belleği çekirdeğe geri verir (`provide`) ve boş buffer bekleyen park edilmiş bir operasyon varsa birini uyandırır.

Veri gönderme: kullanıcı belleği `Loop::allocate` ile alır (`WritePool`'dan bir `WriteBuffer`) ya da kendi baytlarını verir, yazma operasyonu da kopyalamadan oradan gönderir. `WriteBudget` kuyruktaki baytları sayar; böylece kullanıcı yavaş bir karşı taraf için hızını düşürebilir.

Bir operasyonu durdurma: `Operation::stop` onu iptal edilmiş olarak işaretler, çekirdekten iptal etmesini ister (`Loop::cancel`) ve nesneyi loop'a teslim eder (`Loop::retire`). Çekirdek yine de onun için son bir CQE gönderir; `Operation::complete` bunun üzerine `discard` çağırır (buffer'ları geri verir) ve `Loop::release` nesneyi serbest bırakır. Çekirdeğin serbest bırakılmış belleğe asla dokunmamasının nedeni budur.

## Dosyalar

### `Tsunagi/CMakeLists.txt` — `tsunagi` kütüphanesini derler

CMake 3.25 veya daha yeni. Proje `tsunagi`, dil CXX.

#### `CMAKE_EXPORT_COMPILE_COMMANDS ON`
Editörler ve araçlar için `compile_commands.json` yazar.

#### `pkg_check_modules(URING REQUIRED IMPORTED_TARGET liburing)`
`liburing`'i pkg-config ile bulur; yoksa build başarısız olur. `PkgConfig::URING` hedefi PUBLIC olarak bağlanır, yani tsunagi'yi kullanan herkes liburing'e de bağlanır.

#### `TSUNAGI_SANITIZE` seçeneği (varsayılan OFF)
ON olduğunda derleme ve bağlama seçeneklerine `-fsanitize=address,undefined -fno-omit-frame-pointer` ekler (test çalıştırmaları için).

#### `TSUNAGI_SOURCES`
`file(GLOB_RECURSE ... CONFIGURE_DEPENDS src/*.cpp)`: `src/` altındaki her `.cpp` derlenir, bu yüzden yeni bir kaynak dosya CMake'te değişiklik gerektirmez.

#### `tsunagi` hedefi (STATIC kütüphane)
- `cxx_std_23` PUBLIC'tir: kullanıcılar da C++23 ile derlemelidir (header'lar `std::expected` kullanır).
- `include` PUBLIC bir include dizinidir (böylece kullanıcılar için `#include "tsunagi/..."` çalışır).
- `-Wall -Wextra` PRIVATE'tır (yalnızca kütüphaneyi derlerken).

#### LTO bloğu
Yalnızca `PROJECT_IS_TOP_LEVEL` ise (tsunagi alt proje olarak değil, tek başına derleniyorsa): `check_ipo_supported` kontrol eder ve Release build'lerde interprocedural optimization'ı (prosedürler arası optimizasyon) açar. Yorum, üst projenin bunu neden kendisinin karar verdiğini açıklar: aksi halde linker'ı LTO nesnelerini okuyamaz.

#### örnekler ve testler bloğu
Yalnızca top level ise: `examples/hello_http`, `examples/multithread_http`, `examples/udp_echo`, `examples/udp_sockperf` ekler, `enable_testing()` çağırır ve `tests` ekler. Alt proje olarak bunların hiçbiri derlenmez.

### `Tsunagi/include/tsunagi/tsunagi.hpp` — şemsiye header

Yalnızca `#include`'lar: buffer, buffer_ring, loop, operation, options, timer, write_budget, write_pool, fs/file, net/address, net/options, net/socket, net/tcp, net/udp. Kullanıcı yalnızca bunu include edebilir. `callback_operation.hpp`, `completion.hpp`, `buffer_operation.hpp` veya `page_memory.hpp` dosyalarını doğrudan include etmez (bazıları başka header'lar üzerinden gelir).

### `Tsunagi/include/tsunagi/net/tcp.hpp` ve `net/udp.hpp` — küçük şemsiye header'lar

`tcp.hpp`, `tcp/listener.hpp` ve `tcp/stream.hpp` dosyalarını include eder. `udp.hpp`, `udp/udp_socket.hpp` dosyasını include eder.

### `Tsunagi/include/tsunagi/core/options.hpp` — bir Loop'un tüm ayar düğmeleri

Yalnızca sabitler, enum'lar ve `LoopOptions` struct'ı. Değerler için sondaki tabloya bakın.

#### `kDefaultBufferCount`, `kDefaultBufferSize`
Loop'un çekirdeğe kaç alma buffer'ı verdiği (256) ve her birinin boyutu (4 KiB). Sayı ikinin kuvveti olmalıdır (io_uring buffer ring'lerinin kuralı).

#### `kWriteSmallSize`, `kWriteMediumSize`, `kWriteLargeSize`
Yazma havuzunun slot boyutları: 4 KiB, 64 KiB, 1 MiB.

#### `kDefaultWriteSmallCount`, `kDefaultWriteMediumCount`, `kDefaultWriteLargeCount`
Her boyuttan kaç slot olduğu: 256, 32, 4.

#### `kDefaultWriteOverflowLimit`
Havuzdaki tüm slotlar kullanımdayken heap (yığın bellek) en fazla bu kadar bayt verebilir (64 MiB). Bundan sonra `allocate` hiçbir şey döndürmez.

#### `enum class HugePageMode { Auto, Hugetlb, Off }`
`PageMemory`'nin bellek isteme biçimi. Auto: varsa ayrılmış huge page'ler (büyük sayfalar), yoksa transparent huge page'ler. Hugetlb: yalnızca ayrılmış huge page'ler; ayrılmış sayfalar için `mmap` başarısız olursa (örneğin havuz boşsa) exception fırlatır. Off: normal sayfalar.

#### `enum class BufferMode { Fixed, Incremental }`
Fixed: her recv tam bir buffer kullanır. Incremental: birkaç recv, dolana kadar tek bir buffer'ı paylaşır (küçük mesajlar daha az bellek harcar).

#### `kDefaultEntries`, `kDefaultFixedFiles`, `kDefaultBusyPollUs`
SQ boyutu 4096; direct descriptor (doğrudan tanımlayıcı) tablosu 65536; NAPI busy poll 50 mikrosaniye.

#### `enum class FileMode { Normal, Fixed }`
Normal: stream'ler normal dosya tanımlayıcıları (file descriptor) kullanır. Fixed: stream'ler ring'in içindeki bir tabloda yaşar ("direct descriptors"); bu durumda bir stream'in `fd()` değeri gerçek bir FD değil, ring tablosunda bir indekstir.

#### `enum class SubmitMode { Normal, Sqpoll }`
Normal: `run()` bir sistem çağrısıyla gönderir. Sqpoll: bir çekirdek thread'i SQ'yu okur, böylece sistem çağrıları ortadan kalkar, ama bir CPU yakar.

#### `enum class NapiMode { Off, BusyPoll }`
BusyPoll: beklerken ağ kartını yoklar (poll); gecikme düşer ama bir CPU kullanır.

#### `struct LoopOptions`
Alanlar (varsayılanlarıyla): `entries`, `buffer_count`, `buffer_size`, `fixed_files`, `busy_poll_us`, `write_small_count`, `write_medium_count`, `write_large_count`, `write_overflow_limit`, `cpu` (-1, thread'i sabitleme demektir), `registered_buffers` (false; `WriteMode::ZctxFixed` için gerekir; iki havuz da `ulimit -l` sınırına sayılır), `huge_page_mode` (Auto), `buffer_mode` (Fixed), `file_mode` (Normal), `submit_mode` (Normal), `napi_mode` (Off). `Loop`, `BufferRing`, `WritePool` tarafından okunur. Küçük örnek: `LoopOptions o; o.cpu = 2; o.buffer_size = 16*1024; Loop loop(o);`.

### `Tsunagi/include/tsunagi/core/completion.hpp` — CQE bekleyen her şeyin tabanı

#### `class detail::Completion`
Soyut (abstract). Adresi SQE'ye `user_data` olarak konur; CQE geldiğinde loop `user_data`'yı geri çevirir ve `complete(res, flags)` çağırır. Multishot operasyonlarda `complete` birden fazla kez çağrılır. Sanal (virtual) bir destructor'ı vardır. Alt sınıfları: `Operation`, `Loop::Waker`, `Loop::Ignorer`.

### `Tsunagi/include/tsunagi/core/operation.hpp` ve `src/core/operation.cpp` — tüm soket/dosya/timer operasyonlarının tabanı

`Operation`, loop'unu, fd'sini, fd'nin bir direct descriptor olup olmadığını ve iki bayrağı bilen bir `Completion`'dır: `armed_` (çekirdekte) ve `cancelled_` (sahibi vazgeçti). Alt sınıflar `prepare` (SQE'yi doldur), `finish` (bir CQE'yi çöz) ve `discard` (durdurulmuş bir operasyonun CQE'sinin taşıdığını serbest bırak) fonksiyonlarını uygular. Sonuçların kullanıcıya nasıl ulaştığını bilmez, bu yüzden callback API'si yalnızca bir seçenektir (bkz. `CallbackOperation`); mimari coroutine'lere hazır kalır.

#### `kMaxStep` (0x7ffff000)
Tek bir SQE'nin en fazla bayt sayısı. Linux tek bir okuma, yazma ya da göndermede bundan fazlasını taşımaz ve bir SQE'de uzunluk için yalnızca 32 bit vardır. `FileOperation` ve `WriteOperation` daha uzun bir çağrıyı bu boyutta adımlara böler.

#### `Operation::Operation(Loop &loop, int fd, bool fixed = false)`
Loop işaretçisini, fd'yi ve fixed bayrağını saklar; `armed_` ve `cancelled_` false olarak başlar.

#### `static void Operation::stop(std::unique_ptr<Operation> operation)`
Bir operasyondan vazgeçer. Null ise ya da armed değilse hiçbir şey olmaz (unique_ptr sadece yok edilir, yani serbest bırakılır). Armed ise: `cancelled_` ayarlanır, `Loop::cancel` ve `Loop::retire` çağrılır, böylece loop nesneyi son CQE'sine kadar hayatta tutar. `Timer::stop`, `Listener`, `Stream`, `UdpSocket`, `File` tarafından çağrılır (grep: timer.cpp, listener.cpp, stream.cpp, udp_socket.cpp, file.cpp). Uç durum: armed olmayan bir operasyon hemen serbest bırakılır.

#### `void Operation::arm()`
Bir SQE alır (`Loop::get_sqe(this)`, exception fırlatabilir), `prepare`'in doldurmasına izin verir, `uses_fixed_file()` true ise `IOSQE_FIXED_FILE` ekler, sonra `armed_ = true` yapar. Not: `armed_`, `prepare`'den sonra ayarlanır.

#### `bool Operation::armed() const`
Operasyon çekirdekte mi.

#### `virtual bool Operation::active() const`
Daha fazla sonuç teslim edecek mi. Taban: `armed_` ile aynı. Alt sınıflar bunu genişletir (park edilmiş recv, duraklatılmış recv, yeniden deneyen accept), çünkü çekirdeğin dışında bir şey bekliyor olabilirler.

#### `virtual bool Operation::uses_fixed_file() const`
Taban `fixed_` döndürür. `WriteOperation` bunu override eder, çünkü bir adım başka bir şeyi hedefleyebilir (dosyalar bir pipe üzerinden gider).

#### `void Operation::complete(int res, uint32_t flags)`
Loop tarafından her CQE için çağrılır. `IORING_CQE_F_MORE` ayarlı değilse çekirdek başka CQE göndermeyecektir, bu yüzden `armed_ = false` yapılır. İptal edilmemişse `finish` çağrılır. İptal edilmişse: `discard` çağrılır ve başka CQE gelmiyorsa (`!armed_`) bu nesneyi silen `Loop::release(this)` çağrılır. `release`'ten sonra nesnenin hiçbir şeyine dokunulmamalıdır (kod hemen ardından döner).

#### `Loop &Operation::loop() const`, `int Operation::fd() const`
Korumalı (protected) getter'lar.

#### korumalı saf sanal (pure virtual) `prepare`, `finish`, `discard`
`finish` yorumu: `armed()` false ise nesne çağrı sırasında yok edilebilir (kullanıcı callback'i sahibini silebilir).

### `Tsunagi/include/tsunagi/core/callback_operation.hpp` — bir operasyonun sonuçlarını callback'e çevirir

#### `template <Base, Result> class detail::CallbackOperation : public Base`
Constructor bir `std::function<void(Result)>` alır ve diğer argümanları `Base`'e iletir. `stream.cpp`, `udp_socket.cpp`, `listener.cpp` tarafından kullanılır. (Timer'ın kendi ikizi vardır: timer.cpp içindeki `CallbackTimer`.)

#### `void deliver(Result result) override`
`armed()` ise operasyon hâlâ çekirdektedir, yani callback içinden kimse onu yok edemez ve doğrudan `callback_` çağrılır. Armed değilse sahibi nesneyi callback içinde yok edebilir, bu yüzden callback'i ölecek üyeden çalıştırmamalıdır. Yerel bir `callback` oluşturur: `active()` ise (daha fazla teslim edecekse) `callback_`'i kopyalar, değilse dışarı taşır (move). Sonra yereli çağırır. Tuzak: callback nesneyi yok ederse, çağrıdan sonra üyelerle ilgili hiçbir şey kullanılmamalıdır (kod kullanmaz).

### `Tsunagi/include/tsunagi/core/loop.hpp` ve `src/core/loop.cpp` — olay döngüsü (event loop)

Bir `Loop`, onu oluşturan thread'e aittir; yalnızca `post()` diğer thread'lerden güvenlidir. Kopyalanamaz veya taşınamaz (çekirdek ring adresini tutar; tamamlanmalar loop'u işaret eder). Özel (private) üyeler: `options_`, `ring_`, `running_`, `stopping_`, `pending_` (hâlâ en az bir CQE üretecek operasyonlar), `next_ticks_`, `retired_` (hayatta tutulan tamamlanmaların map'i), `ignorer_`, `buffers_`, `write_pool_`, `wake_fd_`, `posted_mutex_`, `posted_`, `waker_`.

#### loop.cpp içindeki sabitler
`kCqMultiplier` = 4 (CQ, SQ'nun 4 katıdır çünkü multishot SQE'lerden fazla CQE üretir), `kSqThreadIdle` = 1000 ms (SQPOLL thread'inin uyku süresi), `kRegisteredRegions` = 2, `kReceiveRegion` = 0, `kWriteRegion` = 1 (iki kayıtlı bellek bölgesinin indeksleri).

#### `Loop::Loop(const LoopOptions &options)`
Her hatada `std::system_error` fırlatır. Adımlar sırasıyla:
1. `cpu >= 0` ise: mevcut thread üzerinde `sched_setaffinity`, böylece ring belleği o CPU'nun yakınında ayrılır.
2. Ring parametreleri: `IORING_SETUP_SINGLE_ISSUER | SUBMIT_ALL | CQSIZE`, `cq_entries = entries * 4`. `Sqpoll` modunda `IORING_SETUP_SQPOLL` ve `sq_thread_idle` eklenir; aksi halde `DEFER_TASKRUN | TASKRUN_FLAG` eklenir (yorum, bunların çekirdek thread'iyle birlikte kullanılamayacağını söyler).
3. `io_uring_queue_init_params`.
4. Bir try bloğunun içinde (çünkü constructor fırlatırsa destructor çalışmaz): `io_uring_register_ring_fd` (yalnızca optimizasyon, sonuç yok sayılır); `FileMode::Fixed` ise `fixed_files` slotluk `io_uring_register_files_sparse`; `NapiMode::BusyPoll` ise `busy_poll_us` ile `io_uring_register_napi`; `BufferRing` ve `WritePool` oluşturulur; `registered_buffers` ise `io_uring_register_buffers` ile iki bölge (alma buffer'ları, yazma havuzu) kaydedilir; `wake_fd_` olarak bloklayan bir `eventfd` (`EFD_CLOEXEC`) oluşturulur; `waker_.arm()` çağrılır.
5. catch bloğu açıksa eventfd'yi kapatır, havuzu ve buffer'ları sıfırlar, `io_uring_queue_exit` çağırır ve yeniden fırlatır.

Waker armed olduğu için `pending_`, constructor'dan hemen sonra 1'dir.

#### `Loop::~Loop()`
Önce `io_uring_submit` (kuyruktaki close'lar çalışmalıdır ki ring üzerinden kapatılan bir FD açık kalmasın), `retired_` temizlenir (emekli edilmiş operasyonlar buffer tutuyor olabilir), kayıtlıysa buffer'ların kaydı silinir, yazma havuzu ve buffer'lar sıfırlanır, `io_uring_queue_exit`, `wake_fd_` kapatılır. Sıra önemlidir: buffer'lar ancak onları tutan her şeyden sonra serbest bırakılır.

#### `Loop::Ignorer::complete(int, uint32_t)`
Hiçbir şey yapmaz. Kimsenin beklemediği SQE'lerin (cancel'lar, close'lar) hedefidir.

#### `Loop::Waker` (`Waker(Loop&)`, `arm()`, `complete`)
`arm()`, eventfd'den `value_` içine 8 baytlık bir okuma kuyruğa alır. `complete`, `posted_mutex_`'i kilitler, her posted fonksiyonu `next_ticks_`'e taşır, `posted_`'i temizler, kilidi açar ve yeniden arm eder. Başka bir thread'in uyuyan bir loop'u uyandırma yolu budur.

#### `void Loop::run()`
`running_ = true`, `stopping_ = false` yapar, sonra `while (running_ && (has_work() || !next_ticks_.empty())) wait();` döngüsünü çalıştırır. Sonunda iki bayrak da false olur. Yani `run()`, `stop()` çağrıldığında ya da geriye hiçbir şey kalmadığında döner.

#### `void Loop::stop()`
`stopping_ = running_; running_ = false;`. Mevcut iterasyondan sonra etkili olur; `stopping_`, `wait()`'in bloklamamasını sağlar. `run()` çalışmıyorsa `stopping_` false kalır (böylece başıboş bir stop sonradan hiçbir şey yapmaz). Thread güvenli değildir: başka bir thread'den `post([&]{ loop.stop(); })` kullanın.

#### `void Loop::next_tick(std::function<void()> fn)`
Bir fonksiyonu sonraki iterasyon için kuyruğa alır. Yalnızca aynı thread. `has_work()` tarafından sayılmaz, ama `run()` ayrıca `next_ticks_`'e de bakar.

#### `void Loop::post(std::function<void()> fn)`
Tek thread güvenli çağrı. Mutex'i kilitler, fonksiyonu `posted_`'e iter, eventfd'ye 1 yazar; hepsi kilit tutulurken yapılır (yorum: kilit açılır açılmaz loop fonksiyonu çalıştırabilir ve bekleyen kişi hemen ardından loop'u yok edebilir; bu yüzden kilit açıldıktan sonra loop'un hiçbir şeyine dokunulmaz). Yazma sonucu bilerek yok sayılır. Uyuyan bir loop'u uyandırır ama `run()`'ı hayatta tutmaz (Waker `has_work` içinde sayılmaz).

#### `bool Loop::has_work() const` (private)
`pending_ > 1`: Waker dışında bir şey çekirdekte.

#### `const LoopOptions &Loop::options() const`, `detail::BufferRing &Loop::buffers()`
Getter'lar. Operasyonlar ve buffer kodu tarafından kullanılır.

#### `std::optional<WriteBuffer> Loop::allocate(std::size_t size)`
`WritePool::allocate`'e iletir. Havuz ve overflow ikisi de doluysa boş döner (genelde karşı taraflar çok yavaştır).

#### `const WriteStats &Loop::write_stats() const`
Havuzun sayaçları.

#### `int Loop::fixed_index(std::string_view data) const`
`registered_buffers` kapalıysa -1; veri alma buffer ring'indeyse 0; yazma havuzundaysa 1; aksi halde -1 döndürür. `ZctxFixed` gönderimlerini seçmek için `write_operation.cpp` ve `send_operation.cpp` tarafından kullanılır.

#### `io_uring_sqe *Loop::get_sqe(Completion *completion)`
Boş bir SQE alır. Kuyruk doluysa: yer açmak için `io_uring_submit` (hatada fırlatır), yeniden dener; Sqpoll modunda yer olana kadar `io_uring_sqring_wait` ile döner; aksi halde `EBUSY` fırlatır. `user_data`'yı completion'a ayarlar ve `pending_`'i artırır. Not: `pending_`, çağıran asla göndermese bile burada artırılır.

#### `void Loop::cancel(Completion *completion)`
O completion için `io_uring_prep_cancel` kuyruğa alır, `ignorer_`'a raporlar. İptal edilen operasyon yine de kendi son CQE'sini alır (genelde `-ECANCELED` ile).

#### `void Loop::close_fixed(int index, bool reset = false)`
Bir direct descriptor'ı ring üzerinden kapatır. `reset` ise: önce `SO_LINGER {1, 0}` ayarlayan bir SQE (böylece close RST gönderir ve gönderilmemiş veriyi atar), `IOSQE_FIXED_FILE | IOSQE_IO_HARDLINK` bayraklı (hard link: eski bir çekirdekte setsockopt başarısız olsa bile close çalışır). Sonra `io_uring_prep_close_direct`. Çağıranlar: `accept_operation.cpp`, `stream.cpp`.

#### `void Loop::close_fd(int fd)`
`io_uring_prep_close` kuyruğa alır, böylece close kendisinden önce kuyruğa alınan operasyonlardan sonra çalışır. Hemen kapatmak, eski bir kuyruktaki operasyon hâlâ o numarayı adlandırırken numaranın yeni bir sokete gitmesine yol açardı. Çağıranlar: `udp_socket.cpp`, `stream.cpp`.

#### `void Loop::retire(std::unique_ptr<Completion>)` / `void Loop::release(Completion *)`
`retire`, nesneyi adresine göre anahtarlanmış olarak `retired_` içinde saklar; `release` onu siler (yok eder). `Operation::stop`, `Operation::complete` ve `file.cpp` tarafından kullanılır.

#### `void Loop::wait()`
Bir iterasyon: `run_ticks()`; `wait_nr` hesaplanır: yalnızca tick yoksa, iş varsa ve durdurulmuyorsa 1 (aksi halde bloklamaması için 0); `io_uring_submit_and_wait`; `EINTR`, `EAGAIN`, `EBUSY` dışındaki hatalar fırlatır; sonra `reap()`.

#### `void Loop::run_ticks()` (private)
Şu an kuyruktaki tick sayısını alır ve tam o kadarını çalıştırır; bu tick'lerin kuyruğa aldığı tick'ler sonraki iterasyonu bekler.

#### `void Loop::reap()` (private)
Her CQE için: `user_data`, `res`, `flags` okunur; dispatch'ten ÖNCE `io_uring_cqe_seen` çağrılır (böylece bir exception aynı CQE'yi iki kez dispatch edemez); `IORING_CQE_F_MORE` ayarlı değilse `pending_--`; sonra `completion->complete(res, flags)`. Tuzak: `complete`, completion'ı yok edebilir; sonrasında asla kullanmayın.

### `Tsunagi/include/tsunagi/core/page_memory.hpp` ve `src/core/page_memory.cpp` — mmap ile gelen bellek

#### `constexpr kHugePageSize` (cpp)
2 MiB.

#### `PageMemory::PageMemory(std::size_t size, HugePageMode mode)`
`size`'ı tam 2 MiB sayfalara yukarı yuvarlar. Mod Off değilse `MAP_HUGETLB | MAP_HUGE_2MB` ile `mmap` dener. Başarısız olursa: `Hugetlb` ile `std::system_error` fırlatır ("mmap hugetlb"); aksi halde düz anonim `mmap` (hatada "mmap" fırlatır), ardından `madvise` ile `MADV_HUGEPAGE` (Auto) ya da `MADV_NOHUGEPAGE` (Off). Yorum: ayrılmış havuz varsayılan olarak boştur, transparent huge page'ler havuz gerektirmez. `huge_pages_`, ayrılmış türün çalışıp çalışmadığını söyler.

#### `PageMemory::~PageMemory()`
`munmap`. Kopyalanamaz veya taşınamaz (çekirdek adresi tutuyor olabilir).

#### `data()`, `size()`, `huge_pages()`
Getter'lar. `size()` yuvarlanmış boyuttur.

### `Tsunagi/include/tsunagi/core/buffer.hpp` ve `src/core/buffer.cpp` — alınan baytlar

Bir `Buffer`, BufferRing belleği içindeki alınmış baytların bir görünümüdür (view). Yaşadığı sürece o bellek çekirdeğe geri verilmez. Yok edilmesi geri verir. Yalnızca taşınabilir (move only).

#### `Buffer::Buffer()`
Boş (null ring).

#### `Buffer::Buffer(BufferRing *ring, uint16_t id, size, offset = 0)`
`BufferRing::take` tarafından oluşturulur. `offset`, baytların buffer içinde nerede başladığıdır (incremental mod).

#### `Buffer::~Buffer()`, move constructor, move assignment
Destructor `reset()` çağırır. Move constructor ring işaretçisini (kaynak null yapılır) ve boyutu (kaynak 0 yapılır) alır. Move assignment önce kendini `reset()` eder, sonra devralır. Kendine move yok sayılır.

#### `std::string_view Buffer::data() const`
Ring yoksa boş görünüm; aksi halde `{address(id) + offset, size}`. Buffer yok edilene kadar geçerlidir.

#### `char *Buffer::mutable_data()`
`data().data()`'nın `const_cast`'idir, böylece baytlar geri gönderilmeden önce değiştirilebilir. Boş bir Buffer üzerinde yazmak için kullanmayın (null döner).

#### `size()`, `empty()`
`empty()`, `size == 0` demektir; bir TCP recv, "karşı taraf kapattı" anlamında boş bir buffer kullanır.

#### `void Buffer::reset()` (private)
Bir ring'e sahipse: `BufferRing::release(id)`, sonra ring null ve boyut 0 yapılır.

### `Tsunagi/include/tsunagi/core/buffer_ring.hpp` ve `src/core/buffer_ring.cpp` — çekirdeğin içinden seçtiği buffer'lar

#### `constexpr kBufferGroup` (cpp)
Grup id'si 0. Loop başına bir grup vardır.

#### `class detail::BufferWaiter`
`resume()` içeren arayüz; `BufferOperation` tarafından uygulanır. Ring boş olduğu için durmuş bir operasyon.

#### `BufferRing::BufferRing(io_uring &ring, count, buffer_size, huge_page_mode, buffer_mode)`
`count * buffer_size` kadar `PageMemory` ayırır, `io_uring_setup_buf_ring` çağırır (Incremental mod için `IOU_PBUF_RING_INC` ile); hatada `std::system_error` fırlatır; sonra 0'dan count-1'e kadar her id'yi `provide` eder. Kopyalanamaz veya taşınamaz.

#### `BufferRing::~BufferRing()`
`io_uring_free_buf_ring`.

#### Getter'lar `group()`, `buffer_size()`, `huge_pages()`, `data()`, `size()`, `available()`
`available()`, kullanıcının tutmadığı buffer sayısıdır (çekirdek bazılarını çoktan kullanmış olabilir).

#### `bool contains(std::string_view data) const`
Veri ring belleğinin içinde mi. `Loop::fixed_index` tarafından kullanılır.

#### `char *address(uint16_t id) const`
`id` numaralı buffer'ın başlangıcı: taban + id * buffer_size.

#### `char *cursor(uint16_t id) const`
Adres artı çekirdeğin o buffer'da zaten kullandığı baytlar (incremental mod: bir sonraki CQE verisinin başladığı yer).

#### `Buffer take(id, consumed, flags)` ve `take(id, consumed, flags, offset, size)`
Bir CQE bayt bildirdiğinde çağrılır. Kısa biçim `take(id, consumed, flags, 0, consumed)` demektir. Uzun biçim: `start = slot.consumed + offset`; `consumed` slota eklenir; `references++`; `finished = !(flags & IORING_CQE_F_BUF_MORE)`; finished ise `available_--` (çekirdek bu buffer'ı bıraktı). `Buffer(this, id, size, start)` döndürür. Uzun biçim, baytların yalnızca bir kısmı kullanıcı içinse kullanılır (örneğin başlığın önce geldiği UDP). Ayrıca `BufferOperation::discard` tarafından da çağrılır ve sonuç hemen atılır, bu da onu serbest bırakır.

#### `void release(uint16_t id)`
Bir referansı bırakır. Referans kalmışsa ya da çekirdek hâlâ buffer'ı dolduruyorsa (`!finished`) döner. Aksi halde slotu varsayılanlara sıfırlar, `provide(id)` ile yeniden verir ve bekleyen bir operasyon varsa ilk bekleyeni çıkarıp `resume()` çağırır. Uç durum: `resume` arm edebilir ve kullanıcı kodu yollarını çalıştırabilir; bir Buffer destructor'ının içinde çalışır.

#### `void provide(uint16_t id)` (private)
`io_uring_buf_ring_add`, `io_uring_buf_ring_advance(1)`, `available_++`.

#### `void park(BufferWaiter*)` / `void unpark(BufferWaiter*)`
`waiters_`'ın sonuna ekler / oradan siler. FIFO.

#### `struct Slot` (private)
`consumed`, `references`, `finished`.

### `Tsunagi/include/tsunagi/core/buffer_operation.hpp` ve `src/core/buffer_operation.cpp` — recv operasyonlarının tabanı

`Operation` ve `BufferWaiter`'ı genişletir. TCP ve UDP `RecvOperation` tarafından kullanılır.

#### `BufferOperation::BufferOperation(Loop&, int fd, bool fixed = false)`
`parked_` false.

#### `BufferOperation::~BufferOperation()`
Park edilmişse kendini `unpark` eder, böylece ring asla ölü bir işaretçi tutmaz.

#### `bool parked() const`, `bool active() const override`
`active()`, `armed() || parked_` demektir.

#### `void resume() override`
Bir buffer boşaldığında ring tarafından çağrılır: `parked_ = false; arm();`.

#### `void wait_for_buffer()` (protected)
Çekirdek buffer olmadığını bildirdiğinde çağrılır. `available() > 0` ise zaten (önceki CQE'lerin callback'leri bazılarını geri vermiştir) hemen arm eder, çünkü kimse onu uyandırmayacaktır. Aksi halde `parked_` ayarlar ve ring'e kaydolur.

#### `void leave_park()` (protected)
Park edilmişse temizler ve `unpark` eder.

#### `void discard(int res, uint32_t flags) override` (protected)
CQE bir buffer taşıyorsa (`IORING_CQE_F_BUFFER`), onu alır (id = `flags >> IORING_CQE_BUFFER_SHIFT`) ve atar, böylece bellek geri döner.

### `Tsunagi/include/tsunagi/core/timer.hpp` ve `src/core/timer.cpp` — timer'lar

#### `enum class TimerMode { Skip, CatchUp }`
Skip: geç kalan bir timer kaçırılan çalışmaları atar ve şimdiden devam eder. CatchUp: kaçırılanları art arda çalıştırır.

#### `using TimerCallback = std::function<void()>`

#### `class detail::TimerOperation : public Operation`
Mutlak bir zamana kadar uyur, böylece geç kalan bir çalışma bir sonrakini kaydırmaz. Alanlar: `next_`, `period_` (0 = bir kez çalış), `mode_`, `time_`.

- Constructor: `next_ = now + first`. fd -1'dir.
- `prepare`: `next_`'i (steady clock = CLOCK_MONOTONIC) `__kernel_timespec`'e çevirir ve `io_uring_prep_timeout(..., IORING_TIMEOUT_ABS)` çağırır.
- `finish`: periyodikse: `next_ += period_`; Skip modunda bu zaten geçmişteyse `next_ = now + period_`; sonra `deliver()`'dan ÖNCE yeniden `arm()` eder. Sonra `deliver()` (pure virtual; armed değilse nesne bu sırada yok edilebilir). `res` sonucu yok sayılır.
- `discard`: hiçbir şey yapmaz.

#### `CallbackTimer` (timer.cpp içindeki anonim sınıf)
`deliver`'ı uygular: armed ise `callback_()` çağrılır; değilse (tek seferlik bitti) callback önce yerele taşınır, çünkü timer'ın sahibi nesneyi callback'ten yok edebilir.

#### `Timer::Timer(Loop&)`, `~Timer()`
Destructor `stop()` çağırır. Move constructor varsayılandır (defaulted); move assignment önce kendini durdurur, sonra loop'u ve operasyonu devralır.

#### `void Timer::after(delay, callback)`
`stop()`, sonra tek seferlik bir `CallbackTimer` oluşturur ve arm eder. Timer'ın o ana kadar yaptığı her şeyin yerini alır.

#### `void Timer::every(period, callback, mode = Skip)`
`stop()`, sonra ilk çalışması bir periyot sonra olan periyodik bir `CallbackTimer`. Uç durum: 0 veya daha küçük bir periyot onu tek seferlik yapar (test `period_.count() > 0`'dır).

#### `void Timer::stop()`
`Operation::stop(std::move(operation_))` sonra sıfırlama. Defalarca çağırmak güvenlidir. Aktif bir timer `run()`'ı hayatta tutar çünkü bekleyen bir SQE'dir.

#### `bool Timer::active() const`
Bir operasyon var ve armed.

### `Tsunagi/include/tsunagi/core/write_budget.hpp` ve `src/core/write_budget.cpp` — kuyruktaki baytları sayar

Sabitler `kDefaultHighWater` = 1 MiB ve `kDefaultLowWater` = 256 KiB; `using DrainCallback = std::function<void()>`.

#### `class detail::WriteBudget`
Üyeler: `pending_`, `high_`, `low_`, `full_`, `drain_`. Fikir: pending high'ın üstüne çıktıktan sonra soket, low'a düşene kadar "yazılabilir değildir" (hysteresis, yani her baytta bir açılıp kapanmaz). Örnek: high 1 MiB, low 256 KiB; 1.5 MiB kuyruğa alırsınız, `writable()` false olur; gönderimler onu 256 KiB'ye indirdiğinde drain callback'i bir kez tetiklenir.

- `set_limits(high, low)`: bunları saklar.
- `on_drain(callback)`: callback'i bir sonraki drain için saklar (tek callback; yenisi eskinin yerini alır).
- `add(bytes)`: `pending_ += bytes`; high'ın üstündeyse `full_ = true`.
- `remove(bytes)`: `pending_ -= bytes`; `full_` ve `pending_ <= low_` ise: `full_ = false` ve drain callback'ini DÖNDÜRÜR (çağıran bu sınıfın dışında çalıştırır); aksi halde boş döndürür. Underflow (alt taşma) kontrolü yoktur: eklenenden fazlasını çıkarmak sayıyı sarar (unclear: çağıranlar dengeyi korur, ama bu TCP/UDP cpp dosyalarındadır, bu bölümde değil).
- `clear()`: pending 0, `full_` false; drain callback'ini korur.
- `pending()`, `writable()` (`!full_`).

### `Tsunagi/include/tsunagi/core/write_pool.hpp` — giden veri için bellek (`WriteBuffer`, `WriteStats`, `WritePool` sınıf gövdeleri; havuzun .cpp'si bu bölümde değil)

#### `class WriteBuffer`
Giden veriyi içinde oluşturmak için bellek; gönderim buradan yapılır, asla kopyalanmaz. Loop'unun thread'ine aittir ve loop'tan önce ölmelidir. Yalnızca taşınabilir. Alanlar `pool_`, `data_`, `size_`, `capacity_`, `size_class_` (negatif, heap demektir).
- `WriteBuffer()` boş; `WriteBuffer(pool, data, capacity, size_class)` havuz tarafından oluşturulur.
- Destructor ve move: `Buffer` ile aynı fikirler; destructor `reset()` çağırır, o da (havuz varsa) `WritePool::release(data, capacity, size_class)` çağırır ve işaretçileri temizler. Taşınmış bir buffer'ın havuzu null'dır, bu yüzden hiçbir şey geri vermez. Boş constructor, havuzsuz size class -1 (heap) kullanır.
- `bool append(std::string_view)`: sona ekler; sığmıyorsa false döndürür ve hiçbir şey eklemez.
- `char *data()`: doğrudan doldurulacak ham bellek; sonra `resize(n)` ne kadarının kullanıldığını söyler.
- `bool resize(size)`: capacity'nin üstündeyse false.
- `void clear()`: baytları unutur, belleği korur.
- `std::string_view view() const`, `size()`, `capacity()`.
- `bool pooled() const`: havuzdan mı heap'ten mi.

#### `struct WriteStats`
`pool_allocations`, `overflow_allocations`, `failed_allocations`, `overflow_bytes` (şu an kullanımdaki heap belleği). `failed_allocations` veya `overflow_allocations` büyürse havuz trafik için çok küçüktür.

#### `class detail::WritePool`
Constructor `WritePool(const LoopOptions&)` (`std::system_error` fırlatır), `allocate(size)` (slotlar ve overflow limiti doluysa boş optional), `release(data, capacity, size_class)`, `data()`, `size()` (kayıt için bölge), `contains(data)`, `stats()`. Private: `SizeClass { slot_size, free }` (free listesi LIFO'dur: en son serbest bırakılan önce kullanılır çünkü hâlâ CPU cache'indedir), `memory_` (bir `PageMemory`), `classes_`, `overflow_limit_`, `stats_`. `allocate(size)` nasıl çalışır (başka bir bölüme ait `src/core/write_pool.cpp`'den): small, medium, large sınıflarını gezer ve slotu yeterince büyük VE boş slotu olan ilkini alır (yani tüm small slotlar kullanımdaysa küçük bir istek medium slota düşebilir); dönen `WriteBuffer`'ın capacity'si slot boyutudur. Hiçbir slot uymazsa (ya da boyut 1 MiB'nin üstündeyse), `overflow_bytes + capacity` `write_overflow_limit` içinde kaldığı sürece `max(size, 1)` bayt `malloc` kullanır; aksi halde (ya da `malloc` başarısız olursa) `failed_allocations` sayılır ve boş döner. Bir heap buffer'ın `release`'i `free` çağırır ve `overflow_bytes`'ı düşürür; bir slot kendi sınıfının free listesinin sonuna geri döner. Constructor, tüm slotlara yetecek büyüklükte (en az 1 bayt, yani en az bir 2 MiB sayfa) tek bir `PageMemory` oluşturur ve onu small, medium, large sırasıyla slotlara keser.

### `Tsunagi/include/tsunagi/fs/file.hpp` — ring üzerinden dosyalar (burada yalnızca header; `src/fs/file.cpp` bu bölümde değil)

Namespace `tsunagi::fs`. Her çağrı ring üzerinden gider ve birçoğu aynı anda çalışabilir.

#### Tipler
`IoResult` = `std::expected<size_t, error_code>`; `IoCallback`; `DoneResult` = `expected<void, error_code>`; `DoneCallback`; `StatusResult`; `StatusCallback`; `OpenResult` = `expected<File, error_code>`; `OpenCallback`.

#### `struct OpenOptions`
`read` (true), `write`, `create`, `exclusive` (create ile birlikte, varsa başarısız ol), `truncate`, `directory` (bir klasör aç, yalnızca içindekileri sync etmek için), `permissions` (0644), `no_follow` (yolun kendisi bir symlink ise `ELOOP` ile başarısız ol; ondan önceki klasörler yine symlink olabilir).

#### `struct FileStatus`
`size`, `directory`.

#### `class File`
Bir dosyayı yok etmek, hâlâ çalışanları durdurur, böylece çekirdek serbest bırakılmış belleğe dokunamaz. Durum, bir `unique_ptr` arkasındaki private bir `State` struct'ındadır; `detail::FileOperation` friend'dir.
- `File(Loop&, int fd, bool owned = true)`: bir FD alır. Sahiplenilmemişse FD sonunda açık kalır (birçok loop bir FD'yi paylaşırken bunu kullanın; her loop ödünç alan bir File tutar ve sahibi onu açık tutar).
- Move constructor/assignment, destructor (sahiplenilen bir FD'yi kapatır).
- `static void open(Loop&, std::string path, OpenOptions, OpenCallback)`.
- `void read(uint64_t offset, std::span<char> buffer, IoCallback)`: buffer'ı offset'ten doldurur; yalnızca dosya sonunda erken durur; buffer callback'e kadar yaşamalıdır.
- `void write(uint64_t offset, std::string_view data, IoCallback)`: verinin tamamını yazar; veri callback'e kadar yaşamalıdır.
- `void write(uint64_t offset, WriteBuffer buffer, IoCallback)`: dosya buffer'ı sona kadar tutar.
- private `write(offset, data, WriteBuffer owner, callback)`: iki public write de burada biter; çağıran veriyi hayatta tutuyorsa owner boştur.
- `void sync(DoneCallback, bool data_only = true)`: önceki yazmalar diske ulaşana kadar bekler; `data_only`, boyut aynı kaldığında dosya zamanlarını atlar.
- `int fd() const` (taşınmışsa -1), `size_t pending() const` (bitmemiş çağrılar).

#### Serbest fonksiyonlar
`remove(loop, path, callback, folder = false)` (bir dosyayı ya da boş bir klasörü siler), `rename(loop, from, to, callback)` (var olan bir hedef tek adımda değiştirilir), `make_directory(loop, path, callback, permissions = 0755)`, `status(loop, path, callback)`.

### `Tsunagi/include/tsunagi/net/socket.hpp` — soketlerin taban sınıfı ve enum'ları

#### Enum'lar
`Protocol {Tcp, Udp}`; `AcceptMode {Single, Multishot}`; `RecvMode {Single, Multishot}`; `PortMode {Exclusive, Shared}` (Shared = SO_REUSEPORT gibi: aynı kullanıcının soketleri portu paylaşır ve çekirdek bağlantıları dağıtır); `IpMode {V4, V6, Dual}` (Dual = IPv4'ü de kabul eden IPv6 soketi, IPv4 karşı tarafları `::ffff:1.2.3.4` gibi görünür); `KeepAliveMode {Off, On}`; `WriteMode {Normal, Zctx, ZctxFixed, Coalesced}` (Normal: çekirdek kopyalar; Zctx: zero copy, NIC kullanıcı belleğini okur, büyük yazmalar için iyi; ZctxFixed: her gönderimde sayfaları sabitlemeden zero copy, `registered_buffers` ve havuzlardan veri gerektirir; Coalesced: kuyruktaki yazmalar tek bir `sendmsg` ile çıkar, yalnızca TCP).

#### `kInvalidFd` = -1.

#### `class net::Socket`
Bir FD'ye sahiptir; yalnızca taşınabilir; sanal destructor onu kapatır. `proto()` pure virtual; `fd()`; `set_fd(fd)` eski FD'yi kapatır ve yenisini alır; `virtual close()` (iki kez çağırmak güvenli); korumalı `release_fd()` sahipliği kapatmadan bırakır. (Gövdeler `src/net/socket.cpp` içindedir, bu bölümde değil.)

### `Tsunagi/include/tsunagi/net/options.hpp` — listen/bind seçenekleri

Sabitler `kDefaultBacklog` = 4096 (çekirdek bunu `net.core.somaxconn` ile sınırlar), `kDefaultKeepAliveIdle` = 60 s, `kDefaultKeepAliveInterval` = 10 s, `kDefaultKeepAliveCount` = 5.

#### `struct ListenOptions`
`accept_mode` (Multishot), `port_mode` (Exclusive), `ip_mode` (V4), `keep_alive_mode` (Off), `backlog`, `keep_alive_idle`, `keep_alive_interval`, `keep_alive_count`.

#### `struct BindOptions`
`port_mode`, `ip_mode`. UDP için.

### `Tsunagi/include/tsunagi/net/address.hpp` — IP adresi artı port

#### `class net::Address`
`sockaddr`, `sockaddr_in`, `sockaddr_in6` içeren bir `union` tutar.
- `Address()` boş.
- `Address(std::string_view ip, uint16_t port)`: ip'yi ayrıştırır; geçersizse `std::system_error` fırlatır.
- `Address(const sockaddr*, socklen_t)`: çekirdeğin doldurduğu bir adresi kopyalar (örneğin `recvmsg`'den).
- `static Address any(IpMode, uint16_t port)`: bir ailenin any-adresi, bind için.
- `ip()` metin; `port()`; `v6()`; sistem çağrıları için `native()` ve `size()`.
(Gövdeler `src/net/address.cpp` içindedir, bu bölümde değil.)

### `Tsunagi/include/tsunagi/net/tcp/accept_operation.hpp` — accept operasyonu (header)

#### `AcceptResult`, `AcceptCallback`
`std::expected<Stream, error_code>` ve onun üzerinde bir fonksiyon.

#### `class detail::AcceptOperation : public Operation`
Constructor `(Loop&, int fd, AcceptMode)`. `active()` override edilmiştir: multishot bir accept, süreç FD'lerden ya da bellekten tükendiğinde bekler ve yeniden dener (private `retrying_` artı bir `Timer retry_`). Korumalı: pure `deliver(AcceptResult)` (armed değilse nesne çağrı sırasında yok edilebilir), `prepare`, `finish`, `discard`. Private: `mode_`, `direct_` (ring tablosuna accept, `FileMode::Fixed` ile kullanılır), `retrying_`, `retry_`. (unclear: yeniden deneme gecikmesi ve tam hatalar, accept_operation.cpp içindedir.)

### `Tsunagi/include/tsunagi/net/tcp/listener.hpp` — TCP listener (header)

#### `class Listener : public Socket`
- `static Listener listen(Loop&, uint16_t port, const ListenOptions& = {})` ve `listen(Loop&, string_view ip, port, options)` (yalnızca bu makinenin 127.0.0.1 ya da ::1 gibi bir adresi). İkisi de `std::system_error` fırlatır.
- `~Listener()` accept'i durdurur; move varsayılandır.
- `void on_accept(AcceptCallback)`: kapalıysa ya da zaten accept ediyorsa fırlatır. Multishot tekrar tekrar çağırır ve FD ya da bellek tükendiğinde yeniden dener (callback bu hataları görür); diğer hatalar onu bitirir; Single bir kez çağırır.
- `close()`, `proto()` (Tcp), `mode()`.
- Private: varsayılan constructor, `open(...)`, `loop_`, `mode_`, `operation_`.

### `Tsunagi/include/tsunagi/net/tcp/recv_operation.hpp` — TCP recv operasyonu (header)

#### `RecvResult`, `RecvCallback`
`expected<Buffer, error_code>`; boş bir Buffer karşı tarafın kapattığı anlamına gelir.

#### `class detail::RecvOperation : public BufferOperation`
Constructor `(Loop&, int fd, bool fixed, RecvMode)`. `pause()` bayt almayı durdurur (baytlar çekirdekte bekler, TCP penceresi karşı tarafı yavaşlatır; yolda olan bir sonuç yine de gelir). `unpause()`, bir pause'un durdurduğu çalışan recv'i yeniden başlatır. `paused()`. `active()` override: duraklatılmış bir recv, unpause'dan sonra yeniden teslim eder. Korumalı: pure `deliver`, `prepare`, `finish`. Private bayraklar: `paused_`, `cancelling_` (çekirdekteki recv'den durması istendi ve son CQE'si hâlâ gelecek), `receiving_` (duraklatıldığında alıyordu).

### `Tsunagi/include/tsunagi/net/tcp/write_operation.hpp` — TCP yazma kuyruğu (header)

#### `WriteResult`, `WriteCallback`, `kMaxCoalesced` = 64
Bir `sendmsg`'in taşıyabileceği en fazla yazma sayısı.

#### `class detail::WriteOperation : public Operation`
Kuyruktaki yazmaları sırayla, her seferinde bir SQE olarak gönderir. Public: constructor `(Loop&, int fd, bool fixed)`; destructor; `write(string_view, Buffer owner, callback, mode)`; `write(WriteBuffer, callback, mode)`; `send_file(file_fd, owned, offset, size, callback)`; `shutdown(callback)` (karşı taraf, kendisinden önceki her şey gönderildikten sonra sonu görür); `zero_copy_in_flight()` (çekirdekte bir zero copy gönderimi var ve sayfaları karşı taraf alana kadar soketin içinde kalır); `budget()`. `prepare`, `finish`, `discard`, `uses_fixed_file`'ı override eder.
Private: `enum class Kind {Data, File, Shutdown}`; `struct PendingWrite` (kind, data, owner, mode, offset = tamamlanan bayt, callback, `write_owner`, `file_fd`, `file_owned`, `file_start`, `file_size`); `enqueue`, `prepare_file` (baytlar dosyadan bir pipe'a, pipe'tan sokete gider), `advance_file`, `close_file`, `prepare_coalesced`, `advance`, `fail(int error)` (kuyruktaki her şeyi başarısız eder; bu nesne bu sırada yok edilebilir). Üyeler: `writes_`, `sent_`, `in_flight_`, `budget_`, `pipe_[2]` (ilk dosya için oluşturulur), `piped_`, `msg_`, `iovecs_[64]`.

### `Tsunagi/include/tsunagi/net/tcp/stream.hpp` — TCP bağlantısı (header)

#### `class Stream : public Socket`
- `Stream(Loop&, int fd, bool fixed = false)`: bağlı bir FD alır; `fixed`, direct descriptor demektir.
- `on_recv(RecvCallback, RecvMode = Multishot)`: kapalıysa ya da zaten alıyorsa fırlatır.
- `pause_recv()`, `resume_recv()`, `recv_paused()`.
- `write(string_view | Buffer | WriteBuffer, callback = {}, WriteMode = Normal)`: kapalıysa fırlatır; veri callback'e kadar yaşamalıdır (string_view için); callback her yazma için bir kez çağrılır, `close()`'dan sonra da; yazmalar çağrı sırasıyla çıkar.
- `send_file(int file_fd, offset, size, callback)`: dosya callback'e kadar açık kalmalıdır; kuyrukta sırasını bekler. `send_file(const std::string &path, callback)`: açar ve hepsini gönderir, açamazsa fırlatır.
- `shutdown(callback = {})`: kuyruğu bitirir ve karşı tarafa başka veri gelmeyeceğini söyler; alma devam eder; callback kapatma anıdır.
- `close()`: operasyonları durdurur, FD'yi kapatır; bitmemiş yazmalar `ECANCELED` ile başarısız olur.
- `pending_bytes()`, `writable()`, `set_write_limits(high, low)`, `on_drain(callback)`, `proto()`, `loop()`.
- Private: `write_operation(const char *name)` (kapalıysa fırlatır), `loop_`, `fixed_`, `recv_`, `write_`.

### `Tsunagi/include/tsunagi/net/udp/recv_operation.hpp` — UDP recv operasyonu (header)

#### `struct Datagram`
`data` (Buffer), `from` (Address), `truncated` (paket bir buffer'dan büyüktü, geri kalanı kayıp). `RecvResult`, `RecvCallback`.

#### `class detail::RecvOperation : public BufferOperation`
Constructor `(Loop&, int fd, RecvMode)`. `active()`, bir multishot recv bir hatadan sonra devam etmeyi beklerken de true'dur. Korumalı `deliver`, `prepare`, `finish`. Private `decode_multishot` ve `decode_single` (CQE düzeni modlar arasında farklıdır), `mode_`, `msg_` (çekirdek onu okur ve single shot'ta doldurur), `from_` (`sockaddr_in6`, iki aile için de yeterince büyük), `retrying_` ve `retry_` (bu beklemenin zamanlayıcısı).

### `Tsunagi/include/tsunagi/net/udp/send_operation.hpp` — UDP gönderme kuyruğu (header)

#### `SendResult`, `SendCallback`
#### `class detail::SendOperation : public Operation`
Constructor `(Loop&, int fd)`; `send(string_view, Buffer owner, Address to, callback, mode)`; `send(WriteBuffer, Address to, callback, mode)`; `budget()`; `prepare`, `finish`, `discard`'ı override eder. Private `struct PendingSend` (data, owner, to, mode, callback, write_owner), `advance`, `sends_`, `sent_`, `budget_`.

### `Tsunagi/include/tsunagi/net/udp/udp_socket.hpp` — UDP soketi (header)

#### `class UdpSocket : public Socket`
- `static bind(Loop&, uint16_t port, const BindOptions& = {})` ve `bind(Loop&, string_view ip, port, options)`; ikisi de `std::system_error` fırlatır.
- `on_recv(RecvCallback, RecvMode = Multishot)`: kapalıysa ya da zaten alıyorsa fırlatır. Multishot bir hatadan sonra devam eder: callback onu alır ve soket 100 ms sonra yeniden alır. Multishot, `BufferMode::Incremental` ile çalışamaz: `ENOTSUP` fırlatır.
- `send_to(string_view | Buffer | WriteBuffer, const Address &to, callback = {}, WriteMode = Normal)`: kapalıysa fırlatır; callback her gönderim için bir kez çağrılır, `close()`'dan sonra da; başarısız bir paket sonrakileri etkilemez.
- `close()` (bitmemiş gönderimler `ECANCELED` ile başarısız olur), `pending_bytes()`, `writable()`, `set_write_limits`, `on_drain`, `proto()`.
- Private: `open(...)`, `send_operation(name)`, `loop_`, `recv_`, `send_`.

## Ayarlar, sabitler ve sınırlar

| Ad | Değer | Anlamı |
|---|---|---|
| `kDefaultBufferCount` | 256 | loop başına alma buffer'ı, ikinin kuvveti |
| `kDefaultBufferSize` | 4 KiB | bir alma buffer'ının boyutu |
| `kWriteSmallSize` / `Medium` / `Large` | 4 KiB / 64 KiB / 1 MiB | yazma havuzu slot boyutları |
| `kDefaultWriteSmallCount` / `Medium` / `Large` | 256 / 32 / 4 | yazma havuzu slotları |
| `kDefaultWriteOverflowLimit` | 64 MiB | havuz doluyken izin verilen heap baytı |
| `kDefaultEntries` | 4096 | SQ boyutu (CQ 4 katı) |
| `kDefaultFixedFiles` | 65536 | direct descriptor tablosu boyutu (FileMode::Fixed) |
| `kDefaultBusyPollUs` | 50 | NAPI busy poll süresi |
| `kDefaultHighWater` / `kDefaultLowWater` | 1 MiB / 256 KiB | yazma bütçesi sınırları |
| `kDefaultBacklog` | 4096 | listen kuyruğu (çekirdek somaxconn ile sınırlar) |
| `kDefaultKeepAliveIdle` / `Interval` / `Count` | 60 s / 10 s / 5 | TCP keep alive |
| `kMaxCoalesced` | 64 | tek bir coalesced sendmsg'deki yazma sayısı |
| `kCqMultiplier` (loop.cpp) | 4 | CQ boyut çarpanı |
| `kSqThreadIdle` (loop.cpp) | 1000 ms | SQPOLL thread'inin boşta kalma süresi |
| `kRegisteredRegions`, `kReceiveRegion`, `kWriteRegion` | 2, 0, 1 | kayıtlı buffer bölgeleri |
| `kBufferGroup` (buffer_ring.cpp) | 0 | provided buffer grup id'si |
| `kHugePageSize` (page_memory.cpp) | 2 MiB | huge page boyutu; boyutlar buna yukarı yuvarlanır |
| `kInvalidFd` | -1 | kapalı soket FD'si |
| CMake `TSUNAGI_SANITIZE` | OFF | ASan + UBSan build |

## Isıran şeyler

- Bir `Loop` tek thread'lidir. Yalnızca `post()` thread güvenlidir. `stop()` ve `next_tick()` dahil diğer her şey loop thread'inde çalışmalıdır.
- `Loop::post`, eventfd'ye yazarken mutex'i bilerek tutar; yazmayı kilidin dışına "optimize etmeyin", bir bekleyen hemen ardından loop'u yok edebilir.
- `Loop::get_sqe`, `pending_`'i hemen artırır; alınan bir SQE hazırlanmalıdır. `has_work()`, `pending_ > 1`'dir çünkü Waker her zaman bir bekleyen SQE'dir.
- `Loop::reap`, `complete`'i çağırmadan önce CQE'yi seen olarak işaretler; `complete` nesneyi silebilir, bu yüzden `finish`/`deliver`'dan sonra nesneye asla dokunmayın.
- `Operation::arm`, `armed_`'ı `prepare`'den sonra ayarlar; `Operation::complete`, `IORING_CQE_F_MORE` yoksa onu temizler. Multishot CQE'ler `armed_`'ı true tutar.
- Bir `Buffer`, `Loop`'undan önce yok edilmelidir (ring belleği loop destructor'ında serbest bırakılır). `WriteBuffer` için de aynı. Yaşayan bir `Buffer` ayrıca bir ring slotunu da tutar: buffer biriktirmek alma operasyonlarının park etmesine yol açar (`BufferOperation::wait_for_buffer`).
- `BufferRing::release`, park edilmiş bir operasyonun `resume()`'unu çağırabilir, yani bir `Buffer`'ı yok etmek bir SQE arm edebilir.
- `Loop::close_fd` bilerek ring üzerinden kapatır; elle kapatmak, yeniden kullanılan bir numaranın kuyruktaki bir operasyon tarafından vurulmasına yol açabilir. Destructor önce kuyruktaki close'ları gönderir.
- Incremental buffer'lar (`BufferMode::Incremental`) UDP multishot recv ile kullanılamaz (`ENOTSUP`).
- `registered_buffers` belleği sabitler (pin); iki bölge de `ulimit -l` sınırına sayılır. Onsuz `fixed_index` -1 döndürür, bu yüzden `ZctxFixed` çalışmaz.
- `Sqpoll` ve `DEFER_TASKRUN` birbirini dışlar; `Sqpoll` her zaman bir CPU kullanır.
- `WriteBudget::remove`, drain callback'ini çağırmak yerine döndürür: çağıran onu (kendi durumu güvenli olduktan sonra) çalıştırmalıdır.
- Pozitif olmayan bir periyotla `Timer::every`, tek seferlik gibi davranır (bkz. `TimerOperation::finish`).
- `Loop` constructor'ının catch bloğu ve destructor aynı sırayla serbest bırakmalıdır: yazma havuzu, buffer'lar, ring, eventfd. Üye eklerken bunu koruyun.
- `LoopOptions::buffer_count` ikinin kuvveti olmalıdır (çekirdek ring'inin kuralı; bu kodda kontrol yok).

## Nasıl değiştirilir

1. **Yeni bir loop seçeneği ekleme** (örneğin yeni bir ring özellik bayrağı): alanı (ve varsa bir varsayılan sabiti) `include/tsunagi/core/options.hpp` içindeki `LoopOptions`'a ekleyin; `src/core/loop.cpp` içindeki `Loop::Loop` constructor'ında okuyun ve başarısız olabilecek bir kurulum gerektiriyorsa try bloğunun içine koyun, böylece catch temizler. Serbest bırakılması gerekiyorsa hem catch bloğunda hem `Loop::~Loop` içinde serbest bırakın.
2. **Yeni bir operasyon türü ekleme** (yeni bir SQE türü): `detail::Operation`'dan (ya da provided buffer'lara alıyorsa `BufferOperation`'dan) türetin; `prepare`, `finish`, `discard` uygulayın; `arm()` çağırın; bir callback'e teslim etmek için `CallbackOperation<YourOp, Result>` ile yeniden türetin (bkz. `stream.cpp`) ve sahibin destructor'ından `Operation::stop` ile durdurun. Yeni `.cpp`, CMake glob'u tarafından otomatik alınır (CMake'i yeniden çalıştırın; `CONFIGURE_DEPENDS` build sırasında bunu yapar).
3. **Yeni bir timer davranışı ekleme**: `timer.hpp` içindeki `TimerMode`'a bir değer ekleyin ve `timer.cpp` içindeki `TimerOperation::finish`'te ele alın.
4. **Varsayılan yazma havuzunu veya sınırları değiştirme**: `options.hpp` içindeki sabitleri (`kWrite*`, `kDefaultWrite*`) ya da `write_budget.hpp` içindeki `kDefaultHighWater` / `kDefaultLowWater` değerlerini düzenleyin; havuzun çok küçük olup olmadığını görmek için yük altında `Loop::write_stats()`'a bakın.
5. **Thread güvenli yeni bir giriş noktası ekleme**: loop'un içine kilit eklemeyin; işi loop thread'inde çalıştıran bir fonksiyonla `post` çağırın.
