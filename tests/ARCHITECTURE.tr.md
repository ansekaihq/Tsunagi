# Tsunagi testlerinin ve örneklerinin mimarisi

Tsunagi, Ansekai'nin io_uring ağ motorudur (Ansekai oyun backend platformudur; HTTP, room, plugin ve oyun mantığı Tsunagi'de değil orada durur). Bu modül Tsunagi'nin test takımı ve dört örnek programdır. Fonksiyon fonksiyon ayrıntılar `guide/tr/tsunagi-tests/` içindedir ([README](../guide/tr/tsunagi-tests/README.md)). İngilizce sürüm: [ARCHITECTURE.md](ARCHITECTURE.md).

## 1. Parçalar ve nasıl konuştukları

```
tests/CMakeLists.txt
  |-- kütüphane tsunagi_test_support (STATIC)
  |       support/test.cpp  (kayıt listesi, skip, main, FD sızıntı kontrolü)
  |       support/net.cpp   (düz soket yardımcıları, open_fds)
  |       support/loop.cpp  (tekrar deneyen open_loop)
  |       support/big_buffer.cpp  (64 MB üzerinde 4 GiB'den uzun adres alanı)
  |       bağlanır: tsunagi + Threads
  |
  `-- 11 program, her biri = bir kaynak dosya + tsunagi_test_support
        core/  loop_test buffer_test timer_test write_pool_test
        net/   socket_test listener_test stream_test file_test udp_test modes_test
        fs/    fs_test

examples/ (4 program, sadece tsunagi'ye bağlanır, test desteği yok)
  hello_http  multithread_http  udp_echo  udp_sockperf
```

- Test dosyaları `support/test.hpp` (makrolar) ve gerekirse `support/net.hpp` ile `support/loop.hpp` dosyalarını include eder. Asla `main` yazmazlar. Tek `main` `support/test.cpp` içindedir.
- `TSUNAGI_TEST(name)` bir `static void name()` ve bir statik `Registration` yapar. `Registration` kurucusu `{name, function}` çiftini `tests()` içine koyar. `tests()` fonksiyon içinde statik bir `std::vector`'dür (böylece ilk kayıttan önce hazırdır).
- Testler public API'yi kullanır: `Loop`, `Timer`, `Stream`, `Listener`, `UdpSocket`, `File`, `Address`, write pool. Bağlantının öbür ucu `support/net.cpp` içindeki düz Linux soketleridir.
- Örnekler `Tsunagi/CMakeLists.txt` içinde, `if(PROJECT_IS_TOP_LEVEL)` bloğunda testlerin yanında kaydedilir.

## 2. Ana veri akışları

Derleme ve çalıştırma:

```
cmake (Tsunagi en üst proje)
  -> add_subdirectory(examples/*) x4
  -> enable_testing(); add_subdirectory(tests)
       tsunagi_add_test(name source) -> add_executable + add_test
                                        TIMEOUT 120, RUN_SERIAL TRUE, -Wall -Wextra
ctest -> programları tek tek çalıştırır
```

Bir program:

```
main(argc, argv)                       (support/test.cpp)
  for test in tests():                 (dosya içinde kaynak sırası)
     argv[1] verilmişse ve ad onu içermiyorsa atla (strstr)
     before = open_fds()
     try   test.function()
     catch Skipped -> "skip <name>: <reason>" yaz; devam
     TSUNAGI_CHECK(fds_are_back(before))   (100 deneme x 1 ms)
     "ok   <name>" yaz
```

Tipik bir ağ testi:

```
Loop loop(options)            bu thread üzerinde ring
pair = socket_pair()          düz TCP: pair.client (test) / pair.server (Tsunagi)
Stream s(loop, pair.server)
write_all(pair.client, ...)   düz bloklayan yazma
s.on_recv(callback)           callback değerleri kontrol eder, stream'i kapatabilir
loop.run()                    bekleyen iş kalmayana kadar çalışır
loop.buffers().available() == buffer_count kontrolü
::close(pair.client)
```

Büyük veri: `write_all` / `read_all` `std::thread` içinde çalışır, çünkü loop thread'i boş kalmalıdır.

Örnekler: `main` worker thread'leri başlatır. Her worker'ın bir `Loop`'u, bir soketi ve kendi client tablosu vardır. `PortMode::Shared` (SO_REUSEPORT) ile her worker aynı porta bağlanır, çekirdek bağlantıları ya da paketleri worker'lara dağıtır.

## 3. Durum ve nerede durduğu

- Sadece bellek. Veritabanı ve ayar dosyası yok.
- Test listesi: `support/test.cpp` içindeki `tests()` statik vector'ü, `main`'den önce dolar.
- Test başına: yerel değişkenler (`Loop`, soketler, sayaçlar, bir write'ın görünümünü tuttuğu string'ler için `std::deque<std::string>`).
- Diskteki dosyalar: `fs_test.cpp` (`TempFolder`) ve `file_test.cpp` (`TempFile`) geçici dosya yapar ve siler. `TempFolder` `mkdtemp("/tmp/tsunagi_fs_XXXXXX")` kullanır; `TempFile` için part dosyalarına bak.
- Önemli çekirdek durumu: kullanıcının kilitli bellek sınırı (`ulimit -l`), açık FD'ler, huge page havuzu.
- `setrlimit` çağıran testler (`RLIMIT_NOFILE` 4096, zero copy yedek testinde `RLIMIT_MEMLOCK` 1024) sınırı geri koymalıdır.

## 4. Thread'ler ve kilitler

- Destek kodunda mutex yok. Bir `Loop` tek thread'e aittir; thread'den güvenli tek giriş `post`'tur (`other_thread_is_rejected` testi diğerlerinin reddedildiğini gösterir).
- Test thread'leri: büyük veri testlerinde `write_all` / `read_all` yardımcı thread'leri; `post` testleri ikinci bir thread başlatır.
- Örnekler: loop başına bir worker thread, hiçbir şey paylaşılmaz. `udp_sockperf` saniyedeki paket için global `g_packets` sayacını kullanır (worker'lar 100 ms'de bir ona ekler, worker 0 her saniye okuyup sıfırlar, relaxed atomic).
- Test programları aynı anda çalışmaz (`RUN_SERIAL`): ring'ler ve zero copy gönderimleri `ulimit -l` sınırını paylaşır.

## 5. Nasıl bozulur, nasıl toparlanır

- `TSUNAGI_CHECK` hatası: `file:line: check failed: <metin>` yazar ve `std::abort()` çağırır. O programın sonraki testleri çalışmaz. ctest programı başarısız sayar.
- FD sızıntısı: test bitince `main` `check failed: fds_are_back(before)` ile abort eder. Mesaj `test.cpp`'yi gösterir; son yazılan `ok` satırı sızdıran testten bir öncekini gösterir.
- `skip(reason)`: `Skipped` fırlatır; `main` yakalar, yazar, devam eder. Atlanan test sızıntı kontrolünden geçmez. Başka thread'den ya da `catch (...)` içinden çağırma.
- `open_loop`: sadece `Loop` `ENOMEM` fırlatırsa 300 kez, 10 ms arayla dener. Başka hata kodu abort eder. 300 denemeden sonra "ulimit -l stays full" diyerek atlar.
- Takılma: veri gelmeyen ve karşı ucu açık bir bloklayan `read_all`, 120 s ctest zaman aşımına kadar takılır.
- Makineye bağlı testler (huge page) beklenen hata kodlarını (`ENOMEM`, `EINVAL`) kabul eder ya da atlar.

## 6. Güvenlik sınırları

Bu modülün kullanıcısı ve dışarıdan ağ girdisi yoktur; sadece loopback ile konuşur.

- `support/net.cpp` hep `INADDR_LOOPBACK` (IPv6 için `in6addr_loopback`) kullanır, asla herkese açık adres kullanmaz.
- Tsunagi hakkında hiçbir şeye güvenmez: test tarafı bilerek düz sistem çağrılarıdır.
- Neyi kontrol eder: sızan FD yok, sızan receive buffer yok, doğru veri ve sıra, iptal ve yok etme güvenliği (destroy'dan sonra callback çalışmamalı, loop emekli edilmiş işlerle ölebilmeli).
- HTTP örnekleri demodur: istek boyutunu sınırlamaz, gövde ayrıştırmaz. Gerçek sunucu olarak kullanma.

## 7. Performans sınırları

- Timer testleri gerçek zamanla 10 ila 60 ms pencere kullanır. `every_keeps_its_period` (üst sınır 260 ms) ve `catch_up_mode_runs_missed_ones` (üst sınır 95 ms) yüklü makinede kararsız olabilir.
- Diğer zamanlamalar: bir peer kapatıldıktan sonra `usleep(10000)`, 100 ms'lik bir yoklama, 200 ms'lik bir timer. `shared_udp_port_gets_packets_on_every_socket` çekirdeğin hash'ine bağlıdır.
- `open_fds` sadece `kMaxCheckedFd` (4096) altındaki FD numaralarına bakar.
- FD kontrolü en fazla yaklaşık 100 ms bekler (`kFdRetries` 100 x `kFdRetryUs` 1000 us); `open_loop` en fazla yaklaşık 3 s bekler.
- Örnekler: `kEntries` 256 (HTTP) ya da 1024 (UDP), `kMaxWorkers` 16; `multithread_http` N. worker'ı CPU N'e sabitleyen 16 sabit worker kullanır ve huge page ister; UDP örnekleri `clamp(hardware_concurrency/2, 1, 16)` worker kullanır.
- İki HTTP örneği de 8080 portunu kullanır (`udp_echo` 9000, `udp_sockperf` 9001), bu yüzden aynı anda tek HTTP örneği çalıştır.

## 8. Nasıl test edilir

Modülün kendisi testlerdir. Dosyalar ve kapsadıkları:

| Dosya | Kapsadığı |
|---|---|
| `core/buffer_test.cpp` | receive buffer havuzu, huge page kipleri, hatalı buffer sayısı |
| `core/loop_test.cpp` | run, tick, completion dağıtımı, stop, exception, `post`, thread kuralı, `cpu` sabitleme, SQPOLL |
| `core/timer_test.cpp` | `after`, `every`, skip ve catch-up, stop, destroy, move, sıra |
| `core/write_pool_test.cpp` | boyut sınıfları, heap'e taşma, kesin sınır, bir kez bırakma, havuz verisini gönderme |
| `fs/fs_test.cpp` | async okuma/yazma, offset, hataların kod olarak gelmesi, oluştur/yeniden adlandır/sil, drop ve move |
| `net/file_test.cpp` | dosya gönderme (tam, parça, kısa, eksik, kopuk, iptal) |
| `net/socket_test.cpp` | `Address`, move ve close, port paylaşımı, bind adresleri |
| `net/listener_test.cpp` | multishot ve single accept, FD bitmesi, IPv6, backlog, keep-alive |
| `net/stream_test.cpp` | receive, write sırası, zero copy, coalesced, shutdown, limitler, pause |
| `net/udp_test.cpp` | multishot receive, bir hatadan sonra da, kesilme, gönderim sırası, IPv6, bekleyen bayt |
| `net/modes_test.cpp` | aynı trafikle 32 motor seçenek birleşimi |
| `support/*` | doğrudan test edilmez; yukarıdakilerin hepsi kullanır |

Çalıştırma: build klasöründe `ctest`, ya da elle tek program, istersen isim filtresiyle: `./loop_test posts`. Filtrede yazım hatası hiçbir şey çalıştırmaz ve yine 0 ile çıkar.

Bazı testler (`a_loop_can_go_once_its_post_ran`) yarış testidir ve sadece çökme ya da sanitizer ile hata verir; arada ASan ya da TSan ile çalıştır.

## 9. Nasıl eklenir ya da değiştirilir

1. Var olan dosyaya yeni test: sonuna `TSUNAGI_TEST(my_name) { ... }` ekle. `Loop loop(kSmallLoop)` kullan (çok kilitli bellek gerekiyorsa `open_loop`), `socket_pair()`, `TSUNAGI_CHECK`. Açtığın her ham FD'yi kapat. Bir Tsunagi nesnesini `close()` ya da destroy ettikten sonra iptallerin bitmesi için bir kez daha `loop.run()` çağır.
2. Yeni test dosyası: `tests/<klasör>/<ad>_test.cpp` yarat, `"tsunagi/tsunagi.hpp"` ve `"support/test.hpp"` include et; `main` yazma. `tests/CMakeLists.txt` içine `tsunagi_add_test(<ad>_test <klasör>/<ad>_test.cpp)` ekle.
3. Çok testin kullandığı yeni yardımcı: `support/net.hpp` (ya da `loop.hpp`) içinde bildir, `.cpp` içinde tanımla; tek dosyada kullanılanlar o dosyanın anonim namespace'ine gider.
4. Yeni destek kaynak dosyası: `add_library(tsunagi_test_support STATIC ...)` listesine ekle.
5. Bazı çekirdeklerde olmayabilecek özellik testi: `std::system_error` yakala, beklenen kodu kabul et, FD açmadan önce `tsunagi::test::skip("reason")` çağır.
6. Yeni örnek: diğerleri gibi `examples/<ad>/CMakeLists.txt` yaz, `Tsunagi/CMakeLists.txt` içinde en üst proje bloğuna `add_subdirectory(examples/<ad>)` ekle.
7. Yavaş makineler: `kFdRetries`/`kFdRetryUs` (`test.cpp`) ya da `kRetries`/`kRetryUs` (`loop.cpp`) değerini değiştir. `RUN_SERIAL`'i asla kaldırma.
8. Tuzaklar: bir write'ın string görünümünü tuttuğu yerde `std::deque<std::string>` kullan; callback'lerin indeksle eriştiği vector'e `reserve` yap (`many_listeners_work_together`); incremental buffer kipi multishot receive yapamaz (`ENOTSUP`), `RecvMode::Single` kullan ve yeniden kur; `File::write`'a referansla verilen veri callback'e kadar yaşamalı.
9. Bir özellik değişince dokunulan reponun `CHANGELOG.md` dosyasında Unreleased altına bir satır ekle (proje kuralı).
