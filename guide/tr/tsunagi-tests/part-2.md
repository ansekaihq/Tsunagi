# tsunagi-tests — bölüm 2: ağ testleri (listener, modes, socket, stream, udp) ve loop test yardımcısı

## Bu bölüm nedir

Ansekai bir oyun backend'idir. Tsunagi, onun altındaki ağ motorudur. Linux `io_uring` üzerine kuruludur (G/Ç işlerini bir halkaya (ring) kuyruklayıp çekirdeğin arka planda bitirdiği bir çekirdek özelliği). Motor `Tsunagi/include` ve `Tsunagi/src` içinde durur. `Tsunagi/tests` klasörü motorun testlerini içerir.

Bu bölüm `Tsunagi/tests/net/` içindeki beş test dosyasını ve `Tsunagi/tests/support/` içindeki bir yardımcı dosyayı kapsar:

- `listener_test.cpp` TCP `Listener`'ı sınar (yeni bağlantıları kabul eder).
- `modes_test.cpp` aynı trafiği motor seçeneklerinin her birleşimiyle ("modlar") çalıştırır.
- `socket_test.cpp` `Address`, soketlerin taşınması ve kapatılması, portlar ve bind adreslerini sınar.
- `stream_test.cpp` TCP `Stream`'i sınar (tek bir bağlantı: alma, yazma, shutdown, limitler, duraklatma).
- `udp_test.cpp` `UdpSocket`'i sınar.
- `support/loop.cpp`, bir `Loop` oluşturan ve çekirdekte kilitli bellek kalmadıysa yeniden deneyen `open_loop` yardımcısıdır.

Aşağıda kullanılan terimler:
- **Loop** = `tsunagi::Loop`, io_uring halkasının sahibi olan ve callback'leri (geri çağrı) çalıştıran nesne. `loop.run()`, beklenecek bir şey kalmayana kadar çalışır.
- **Callback only** (yalnızca callback): tüm asenkron çağrılar daha sonra bir sonuçla çağrılacak bir fonksiyon alır. Sonuçlar `std::expected` benzeri değerlerdir (`has_value()`, `*x`, `.error()`), burada adları `AcceptResult`, `RecvResult`, `WriteResult`, `SendResult`.
- **Buffer ring** (tampon halkası) = çekirdeğin doldurduğu alma tamponları havuzu. `loop.buffers().available()` kaçının boş olduğunu söyler. Testler sonunda bunun `buffer_count` değerine geri döndüğünü kontrol eder; bu, hiçbir tamponun sızmadığını kanıtlar.
- **FD** = file descriptor (dosya tanıtıcısı), işletim sisteminin bir dosya veya soket için verdiği tam sayı.

Her test dosyası tek bir çalıştırılabilir dosyadır. Harness (`support/test.cpp`, başka bölümde) her `TSUNAGI_TEST` fonksiyonunu çalıştırır ve her testten sonra açık FD sayısının öncekiyle aynı olduğunu kontrol eder. Bu yüzden her test açtığı her şeyi kapatmalıdır.

## Baştan sona nasıl çalışır

```
CMakeLists.txt: tsunagi_add_test(name, file)  -> one executable per file, linked with tsunagi_test_support
   |
main() in support/test.cpp  -> runs every TSUNAGI_TEST (or only the ones whose name contains argv[1])
   |
 each test:  Loop loop(options)  -> create a listener / socket pair / udp socket
             -> arm a callback (on_accept / on_recv / write / send_to)
             -> loop.run()  (callbacks fire, the test code checks values with TSUNAGI_CHECK)
             -> check counters, loop.buffers().available(), close raw FDs
   |
 main(): fds_are_back(before) -> retries ~100 times for 1 ms, then aborts if FDs leaked
```

Tipik desen: test bir tarafta sade bir işletim sistemi istemci soketi (`connect_to`, `socket_pair` veya `::socket`), diğer tarafta bir Tsunagi nesnesi oluşturur. Sade taraf bilerek kullanılır; böylece test, Tsunagi'yi değerlendirmek için Tsunagi'ye bağımlı olmaz. Büyük veriler yardımcı thread'lerden geçer (`write_all` ve `read_all`, `std::thread` içinde çalışır) çünkü loop thread'i boş kalmalıdır.

`TSUNAGI_CHECK(cond)` dosyayı, satırı ve koşulu yazdırır, sonra `std::abort()` çağırır. Release derlemelerinde de çalışır (`assert`'ten farklı olarak). Yani tek bir başarısız kontrol tüm test çalıştırılabilir dosyasını öldürür.

## Dosyalar

### `Tsunagi/tests/net/listener_test.cpp` — `tsunagi::net::tcp::Listener` testleri

CMake hedefi `listener_test` ile çalıştırılır. Accept'i iki modda sınar (`AcceptMode::Multishot` = kurulan tek bir accept birçok callback verir; `AcceptMode::Single` = her kurulumda tek callback, yeniden kurmayı kendiniz yaparsınız), ömür kurallarını, FD'lerin tükenmesini, keep-alive ve nodelay seçeneklerini, backlog'u ve IPv6'yı.

İsimsiz bir namespace içindeki dosyaya özel yardımcılar:

#### `kSmallLoop`
`LoopOptions{.entries = 64, .buffer_count = 16, .buffer_size = 2048}`. Hemen hemen tüm testlerin kullandığı küçük bir loop. `entries` halkanın boyutudur.

#### `kIgnore`
Bir `AcceptResult` ile hiçbir şey yapmayan callback. Test yalnızca bir accept kurmak istediğinde kullanılır.

#### `kNever`
Çağrılırsa testi başarısız kılan (`TSUNAGI_CHECK(false)`) callback. Bir callback'in ÇAĞRILMADIĞINI kanıtlamak için kullanılır, örneğin listener yok edildikten sonra.

#### `error_of(Function)`
Şablon (template) yardımcı. Fonksiyonu çalıştırır; `std::system_error` fırlatırsa `error.code().value()` döndürür (bir `errno` değeri). Hiçbir şey fırlatılmazsa 0 döndürür. "Bu çağrı EALREADY ile fırlatmalı" gibi kontroller için kullanılır.

#### `multishot_accepts_all`
Port 0 üzerinde (çekirdek boş bir port seçer) bir listener oluşturur, 50 sade istemci bağlar, `on_accept`'i kurar ve 50. accept'ten sonra listener'ı kapatır. Her `AcceptResult`'ın bir değeri olduğunu ve `stream->loop() == &loop` olduğunu kontrol eder. Sonunda her istemci 0 bayt okumalıdır (akış sonu), çünkü kimsenin tutmadığı akışlar callback döndüğünde kapatılır. Multishot'un her şeyi kabul ettiğini ve bırakılan akışların kapandığını kanıtlar.

#### `accepted_streams_have_no_delay`
Kabul edilen akış üzerinde `getsockopt` ile `TCP_NODELAY` okur ve 1 bekler. Yani motor, kabul edilen soketlerde Nagle'ı varsayılan olarak kapatır (küçük paketleri birleştirmek için beklemez).

#### `single_fires_once`
`AcceptMode::Single` modunda iki bekleyen istemciyle, ilk `on_accept` bir kez tetiklenir (`accepted == 1`), `loop.run()` döner, sonra ikinci bir `on_accept` ikinci istemciyi alır (`accepted == 2`). Bir kurulum = bir accept olduğunu gösterir.

#### `single_can_rearm_from_its_callback`
Özyinelemeli (recursive) bir callback (`AcceptCallback callback`), 5 istemci kabul edilene kadar kendi içinde `listener.on_accept(callback)` çağırır. Callback içinde yeniden kurmanın geçerli olduğunu kanıtlar.

#### `close_in_single_callback`
Listener'ı kendi accept callback'i içinde kapatır. `loop.run()` sonrasında `listener.fd() == kInvalidFd` olur.

#### `wrong_on_accept_calls_fail`
Kuruluyken ikinci `on_accept` `EALREADY` fırlatır. `close()` sonrası `on_accept` `EBADF` fırlatır. Sonra iptal edilen accept'in bitebilmesi için `loop.run()` çağrılır.

#### `listener_can_move_while_accepting`
Accept'i kurar, sonra `Listener`'ı bir `std::optional<Listener>` içine taşır. Callback `moved`'u kapatır. Bekleyen işlemin nesne taşındığında nesneyle birlikte gittiğini kanıtlar (iç durum eski adrese bağlı değildir).

#### `destroyed_listener_ends_run`
Kurulu accept'i olan listener kapsam dışına çıkar. Sonraki `loop.run()` dönmelidir (accept iptal edilir) ve `kNever` çağrılmamalıdır.

#### `loop_can_die_with_a_retired_accept`
Accept'i kurar, listener'ı kapatır ve `Loop`'un hiç çalıştırılmadan yok edilmesine izin verir. Çökmemeli veya sızıntı yapmamalıdır (loop yıkıcısı "retired" bir accept'i temizlemek zorundadır; yani iptal edilmiş ama henüz bitmemiş).

#### `connection_of_a_cancelled_accept_is_closed`
`on_accept` kurulduktan sonra bir istemci bağlanır ve listener hemen sonra yok edilir. Ardından `loop.run()`. Çekirdek iptal edilen işleme zaten bir bağlantı kabul etmişse motor o FD'yi kapatmalıdır. `main` içindeki FD sayısı kontrolü sızıntıyı yakalar.

#### `move_assign_stops_the_old_accept`
`first.on_accept(kNever); first = std::move(second);` Taşıyarak atama eski accept'i iptal etmeli ve eski FD'yi kapatmalıdır. Sonra `first.close()` ve `loop.run()`.

#### `out_of_fds_recovers_by_itself`
`RLIMIT_NOFILE`'ı 4096'ya düşürür, tüm FD'leri `dup(0)` ile doldurur ve accept'i kurar. Callback'ler `EMFILE` hatası alır. Test, hata callback'i içinde `on_accept` çağırmanın `EALREADY` fırlattığını kontrol eder (listener hâlâ kurulu ve kendi kendine yeniden deniyor). İkinci hatadan sonra FD'leri serbest bırakır ve limiti geri yükler. Listener bundan sonra bekleyen istemciyi iletmelidir (`accepted == 1`). Beklenti: `errors == 2`. Yan etki: bir süreç limitini değiştirir, sonunda geri yüklenir. (belirsiz: motorun yeniden denemeler arasında ne kadar beklediği `src` içindedir, bu dosyada değil.)

#### `closing_in_a_retry_stops_it`
Aynı FD tükenmesi kurulumu, ama callback ilk hatada listener'ı kapatır. Beklenti: tam olarak bir hata, yeniden deneme döngüsü durur. Limitler ve FD'ler `loop.run()` sonrasında geri yüklenir.

#### `keep_alive_mode_reaches_the_stream`
Listener seçenekleri `keep_alive_mode = On, keep_alive_idle = 42, keep_alive_interval = 7, keep_alive_count = 3`. Kabul edilen akış `SO_KEEPALIVE == 1`, `TCP_KEEPIDLE == 42`, `TCP_KEEPINTVL == 7`, `TCP_KEEPCNT == 3` göstermelidir. Yerel lambda `option(fd, level, name)` tek bir soket seçeneğini okur.

#### `keep_alive_is_off_by_default`
Varsayılan seçenekler, kabul edilen akışlarda `SO_KEEPALIVE == 0` verir.

#### `backlog_limits_waiting_connections`
`backlog = 1` olan, hiç kurulmayan listener. İki istemci bağlanır (çekirdek backlog + 1 kabul eder). Üçüncü bir bloklamayan `connect` `EINPROGRESS` verir ve `poll(POLLOUT, 100 ms)` 0 döndürür, yani beklemede kalır. Backlog seçeneğinin `listen()`'a ulaştığını kontrol eder. Zamana dayalıdır (100 ms), ama olumsuz bir şeyi iddia eder, bu yüzden yavaş bir makine yanlış başarısızlığa yol açmaz.

#### `ipv6_listener_accepts_ipv6`
`ip_mode = IpMode::V6`, istemci `connect_to_v6` kullanır. Bir accept beklenir.

#### `ipv6_only_refuses_ipv4`
V6 listener: IPv4 bağlantısı `ECONNREFUSED` alır. Yani V6 modu yalnızca IPv6 demektir (`IPV6_V6ONLY`).

#### `dual_listener_accepts_both`
`IpMode::Dual`: hem IPv4 hem IPv6 istemcisi kabul edilir (2 accept).

#### `many_listeners_work_together`
Tek bir loop içinde üç listener, her birinin kendi istemcisi ve callback'i var (`on_accept([&, index]...)`). `listeners.reserve(3)` gereklidir, böylece vektör yeniden tahsis edilmez (callback'ler `index`'i yakalar ve `listeners[index]` kullanır). 3 accept beklenir.

### `Tsunagi/tests/net/modes_test.cpp` — motor seçeneklerinin her birleşimi

Aynı senaryoları tüm seçenek birleşimleriyle çalıştırır. Mod, `LoopOptions` içindeki bir enum'dur: `FileMode` (Normal / Fixed = io_uring "direct descriptors"), `BufferMode` (Fixed / Incremental tamponlar), `SubmitMode` (Normal / Sqpoll = bir çekirdek thread'i gönderim kuyruğunu yoklar), `NapiMode` (Off / BusyPoll = çekirdek ağ kartı kuyruğunu meşgul yoklar), `registered_buffers` (bool) ve yazma başına `WriteMode` (Normal, Zctx = sıfır kopya gönderim, ZctxFixed, Coalesced = birkaç yazmanın tek bir `sendmsg` içinde birleştirilmesi). Burada `open_loop` kullanılır; bu yüzden kullanıcının kilitli bellek limiti doluysa testler başarısız olmak yerine bekler.

Tüm yardımcılar isimsiz bir namespace içindedir.

#### `echo(const LoopOptions&, WriteMode)`
Bir loop, bir listener ve bir istemci açar. İki thread: `writer` 2 MiB gönderir (`random_bytes(2 << 20, 7)`) sonra `shutdown(SHUT_WR)`; `reader` aynı boyutu geri okur. Loop içinde, kabul edilen akış parçaları alır ve her birini verilen modla geri yazar, `received` ve `written` sayar. Karşı tarafın akış sonundan (boş parça) sonra, `written == received` olduğunda akış kapanır. `result == data` ve `loop.buffers().available() == options.buffer_count` kontrol edilir. Parçalar `write` içine taşınır (`std::move(*chunk)`), böylece alma tamponu yazma bitene kadar tutulur ve sonra geri verilir.

#### `lifecycle(const LoopOptions&)`
İki blok.
1. Multishot: 30 istemci; her akış `std::vector<std::unique_ptr<Stream>>` içinde tutulur. Her istemci "x" yazar ve kapanır. Bir akış akış sonunu aldığında `unique_ptr`'ı sıfırlanır, bu da akışı kendi callback'i içinde yok eder. `run` sonrasında tüm işaretçiler null ve tüm tamponlar geri gelmiş olmalıdır.
2. Single accept modu, iki akış almak için bir kez yeniden kurulur. Sonra `streams[0]` üzerinde 16 MiB'lık bir `random_bytes(1 << 24)` yazması kuyruğa alınır ve tüm akışlar temizlenir. Yazma callback'i bir hatayla çağrılmalıdır (`cancelled == 1`); bu, bir akışı yok etmenin kuyruktaki yazmalarını iptal ettiğini ve yine de callback'i çağırdığını kanıtlar.

#### `small_pieces(const LoopOptions&)`
Bir thread 64 KiB'ı 37 baytlık parçalarla yazar (ara sıra 100 us uyur) ve kapanır. Alıcı, 3'ten fazla tutulana kadar `Buffer` nesnelerini `held` içinde tutar, sonra birleştirir ve temizler. Alma tamponlarını bir süre tutmanın veri kaybettirmediğini veya takılmaya yol açmadığını gösterir. Sonuç veriye eşit olmalı ve tüm tamponlar geri dönmelidir.

#### `packets(const LoopOptions&)`
UDP: `send_to` ile gönderilen 200 paket "packet0" ..., çift indeksler `WriteMode::Normal`, tek indeksler `WriteMode::Zctx`. `buffer_mode == Incremental` olduğunda alma `RecvMode::Single` kullanır ve callback içinde yeniden kurulur, çünkü (koddaki yorum) multishot incremental tamponlarda çalışamaz. Aksi halde `RecvMode::Multishot`. 200 gönderimin bittiği, 200 paketin sırayla geldiği ve tüm tamponların geri döndüğü kontrol edilir. (Loopback üzerinde sıra, testin beklediği şeydir; test UDP'nin bunu garanti ettiğini söylemez.)

#### `file_and_shutdown(const LoopOptions&)`
Geçici bir dosyaya 2 MiB yazar (`/tmp/tsunagi_test_XXXXXX` içinde `mkstemp`), tikleri sayan 1 ms'lik tekrarlayan bir `Timer` başlatır (loop'un canlı kaldığını kanıtlar), sonra accept'te: `write("head")`, `send_file(file, 0, size)`, `shutdown(callback)`. Shutdown callback'inde akış kapanır ve zamanlayıcı durur. Bir okuyucu thread'i tam olarak `"head" + data` almalıdır; yani sıra yazma, dosya, sonra yazmaların sonudur. Dosya sonunda kapatılır ve silinir (unlink). `ticks` sayılır ama kontrol edilmez.

#### `run_all(LoopOptions)`
`Normal`, `Zctx`, `ZctxFixed`, `Coalesced` için `echo`'yu, sonra `lifecycle`, `small_pieces`, `packets`, `file_and_shutdown`'ı çalıştırır.

#### `every_mode_combination_works`
Kayıtlı tek test. İç içe beş döngü: `FileMode` {Normal, Fixed} x `BufferMode` {Fixed, Incremental} x `SubmitMode` {Normal, Sqpoll} x `NapiMode` {Off, BusyPoll} x `registered_buffers` {false, true} = 32 birleşim, her biri `run_all` ile. Temel seçenekler: `entries 256, buffer_count 64, buffer_size 4096, fixed_files 4096, write_small_count 16, write_medium_count 2, write_large_count 0`. Yavaş ve ağırdır; CMake ona 120 sn zaman aşımı verir. Makinede bir özellik yoksa (örneğin Sqpoll), `Loop` yapıcısı fırlatabilir (belirsiz: bu `src` içinde belirlenir).

### `Tsunagi/tests/net/socket_test.cpp` — `Address`, taşıma, kapatma, portlar ve bind adresleri

Dosyanın başındaki statik kontroller (derleme zamanı):
- `Listener` kopyalanamaz.
- `Listener` nothrow taşıma ile oluşturulabilir.
- `Stream` ve `UdpSocket` nothrow taşıma ataması yapılabilir.

Yerel yardımcılar: `kSmallLoop` (listener dosyasındaki ile aynı), `is_open(int fd)` (`fcntl(fd, F_GETFD)` çalışıyorsa true, yani FD hâlâ canlı) ve `error_of`.

#### `address_parses_and_prints`
`Address("192.168.1.7", 9000)`: `ip()` metni, `port()` 9000 döndürür. Hatalı metin `"not an ip"` `EINVAL` fırlatır.

#### `address_works_with_ipv6`
`Address("2001:db8::1", 9000)`: `v6()` true, `size()` `sizeof(sockaddr_in6)`'ya eşit; IPv4 için `size()` `sizeof(sockaddr_in)`'e eşit ve `v6()` false.

#### `move_gives_the_fd`
`Listener moved = std::move(listener)` sonrasında yeni nesnede FD vardır, eskisi `kInvalidFd` gösterir.

#### `self_move_keeps_the_fd`
`listener = std::move(same)` (aynı nesne) FD'yi kapatmamalıdır.

#### `move_assign_closes_the_old_fd`
İki `UdpSocket`. `first = std::move(second)` first'ün eski FD'sini kapatır (`!is_open(old_fd)`) ve first, second'ın FD'sine sahip olur.

#### `close_is_safe_twice`
`close()`'u iki kez çağırmak sorun değildir, FD `kInvalidFd` olur ve gerçekten kapanır.

#### `set_fd_replaces_the_old_fd`
`Stream stream(loop, pair.server)` mevcut bir FD'yi sarar. `set_fd(other)` eskisini kapatır ve yenisini alır. Aynı FD ile `set_fd(other)`'ı tekrar çağırmak onu kapatmamalıdır.

#### `protocols_are_right`
`proto()`, `Listener` ve `Stream` için `Protocol::Tcp`, `UdpSocket` için `Protocol::Udp` döndürür.

#### `busy_ports_fail`
Zaten kullanılan bir portta (paylaşımlı mod olmadan) dinlemek veya bind etmek TCP ve UDP için `EADDRINUSE` fırlatır.

#### `shared_port_can_be_used_twice`
`PortMode::Shared` (`SO_REUSEPORT`): bir portta iki listener çalışır. Paylaşımlı mod olmadan üçüncü bir listener `EADDRINUSE` fırlatır.

#### `shared_udp_port_can_be_used_twice`
Yukarıdakiyle aynı, UDP için.

#### `shared_udp_port_gets_packets_on_every_socket`
Paylaşımlı bir portta iki UDP soketi, her biri paketleri sayar. 200 farklı yeni soketten 200 paket gönderilir (fd verilmeyen `send_packet(port, "x")` her seferinde yeni bir soket oluşturur). Çekirdek, gönderici adresinin hash'ine göre bir soket seçer, bu yüzden ikisi de biraz almalıdır (`first_count > 0`, `second_count > 0`). Toplam 200'e ulaşınca ikisi de kapanır. (Bu istatistikseldir: çok şanssız bir hash testi başarısız kılabilir.)

#### `listen_on_a_chosen_address`
`Listener::listen(loop, "127.0.0.2", 0)`. `getsockname` bu adresi gösterir. O porta `127.0.0.1` üzerinden bağlanmak `ECONNREFUSED` verir, yani yalnızca seçilen adres dinler.

#### `listen_on_ipv6_loopback_accepts`
`Listener::listen(loop, "::1", 0)` bir IPv6 istemcisini kabul eder.

#### `wrong_addresses_fail`
IP olmayan metin `EINVAL` verir. `192.0.2.1` (bu makinede olmayan bir dokümantasyon adresi) hem `Listener::listen` hem `UdpSocket::bind` için `EADDRNOTAVAIL` verir.

#### `udp_binds_a_chosen_address`
`UdpSocket::bind(loop, "127.0.0.2", 0)`, o adrese `send_to` ile gönderilen bir paketi alır.

### `Tsunagi/tests/net/stream_test.cpp` — `tsunagi::net::tcp::Stream` testleri

En büyük dosya. `Stream`, bir loop'a bağlı tek bir TCP bağlantısıdır. `on_recv`, `write`, `shutdown`, `close`, `pause_recv` / `resume_recv`, `on_drain`, `set_write_limits`, `pending_bytes`, `writable`, `recv_paused` işlevlerine sahiptir. Testlerin çoğu çifti `socket_pair()` ile kurar (iki sade bağlı soket: `client` testte kalır, `server` bir `Stream`'e verilir), bu yüzden listener gerekmez.

Yerel sabitler: `kSmallLoop` (16 tampon x 1024), `kTinyRing` (yalnızca 4 tampon x 1024, halkayı kurutmaya zorlamak için), `kBigLoop` (256 entry, 64 tampon x 4096). `error_of` öncekiyle aynı.

#### `echo(WriteMode, size)` (yardımcı)
modes_test içindekine benzer, ama bir soket çifti üzerinde. Okur, verilen modla geri yazar, karşı taraf bitince ve hepsi yazılınca kapanır. Verinin eşit olduğunu ve `kBigLoop.buffer_count` tamponun geri döndüğünü kontrol eder.

#### `recv_gets_data_and_end`
İstemci "hello" yazar ve kapanır. Callback "hello"yu, sonra bir boş parça alır (akış sonu, `ends == 1`). Tüm tamponlar geri döner. Burada gösterilen kural: boş ama başarılı bir `RecvResult`, karşı tarafın kapattığı anlamına gelir.

#### `echo_keeps_data_in_normal_mode`, `echo_keeps_data_in_zctx_mode`, `echo_keeps_data_in_coalesced_mode`
Her biri adı geçen yazma modunda `echo(mode, 5 << 20)` (5 MiB) çağırır.

#### `writes_keep_their_order`
1 MiB'lık 20 parça (dönüşümlü `Normal` ve `Zctx`). Her birinin callback'i sayının boyuta eşit olduğunu kontrol eder ve indeksi kaydeder; son sıra 0..19 olmalı ve veri eşit olmalıdır. Yazmalar burada kopyalamadan `std::string_view` benzeri bir girdi alır (dizeler, elemanlarını taşımayan bir `std::deque` içinde canlı kalır).

#### `one_write_can_be_more_than_four_gigabytes`
Bir `BigBuffer`'ın (4,06 GiB) tek bir `write` çağrısıyla gönderilmesi. Karşı taraf baytları çekirdekte atan `MSG_TRUNC` ile okur ve yalnızca sayar. Callback de karşı taraf da uzunluğun tamamını görmelidir.

#### `coalesced_writes_mix_with_normal_writes`
`index % 3`'e göre 100000 / 0 / 5000 bayt boyutlarında 300 yazma, her 7.si `Normal`, diğerleri `Coalesced`. Kapsadığı durumlar: tek bir `sendmsg`'in taşıyabileceğinden fazla yazma, boş yazmalar ve soket tamponundan büyük yazmalar. Tamamlanma sırası 0..299 olmalı, veri eşit olmalıdır.

#### `broken_pipe_fails_the_queue_without_signal`
Önce istemci kapatılır, sonra `Normal` ve `Zctx` modunda 6 x 1 MiB yazma yapılır. Bazı yazmalar başarısız olmalı (`errors > 0`) ve her callback çağrılmalıdır (`errors + successes == 6`). Test süreci `SIGPIPE` yüzünden ölmemelidir ("without signal" bunu ifade eder; motor `MSG_NOSIGNAL` veya benzeriyle göndermelidir; (belirsiz: tam mekanizma `src` içindedir)).

#### `reset_is_delivered_as_error`
İstemci `SO_LINGER {1, 0}` ayarlar sonra kapatır, bu bir TCP reset gönderir. Alma callback'i `ECONNRESET` ile bir hata alır.

#### `single_recv_fires_once`
`on_recv(cb, RecvMode::Single)` "abc"yi bir kez alır, sayı 1, ve `run` döner.

#### `single_recv_can_rearm_from_its_callback`
Callback kendini bir kez yeniden kurar (ve istemci bu sırada "z" yazar). Sayı 2.

#### `wrong_calls_fail`
Kuruluyken ikinci `on_recv` `EALREADY` fırlatır. `close()` sonrası `on_recv` ve `write("x")` `EBADF` fırlatır. Sonra `loop.run()` iptali bitirir.

#### `hoarded_buffers_park_the_recv`
`kTinyRing` ile (4 tampon) callback her parçayı `held` içinde tutar. 4 tane tutulduğunda halka boştur ve motor alımı park eder (bir tampon geri gelene kadar bekler). `loop.next_tick(drain)` onları kopyalayıp serbest bırakır ve alım devam eder. Yazıcı thread 64 KiB gönderir ve kapanır. Sonunda sonuç veriye eşit ve 4 tamponun hepsi geri dönmüş olmalıdır.

#### `parked_stream_can_be_closed`
Halka boş olduğu için park edilmiş akış (4 tampon tutuluyor, 16 KiB gönderildi) kullanıcı tamponları hâlâ tutarken yok edilir. `held.clear()` ve `run` sonrasında 4 tamponun hepsi geri döner ve hiçbir şey çökmez.

#### `many_streams_share_a_tiny_ring`
32 akış, loop'ta yalnızca 256 baytlık 4 tampon, her karşı taraf 8192 bayt gönderip kapandı. Her akış akış sonunda kendini sıfırlar. Beklenti: 32'sinin hepsi kapalı, her akışın verisi doğru, 4 tampon geri. Tampon bekleyen akışların hepsine hizmet verildiğini kanıtlar.

#### `stream_can_die_in_its_recv_callback`
`on_recv` içinde `stream.reset()`. Güvenli olmalıdır.

#### `stream_can_die_in_its_write_callback`
İlk yazmanın callback'i akışı yok eder. Kuyruktaki ikinci yazmanın callback'i `ECANCELED` ile çağrılmalıdır (`cancelled == 1`).

#### `close_cancels_writes_after_the_kernel_leaves`
Üç adet 16 MiB yazma (`Normal` ve `Zctx`), `next_tick` loop'u durdurur, sonra akış kapsamın sonunda yok edilir ve ikinci bir `loop.run()` bitmesine izin verir. 3 callback'in hepsi çağrılmalı (`called == 3`) ve tüm tamponlar geri dönmelidir. "After the kernel leaves" = gönderimler kapatıldığında zaten çekirdeğe verilmişti. Alma callback'i hiç çalışmamalıdır (`TSUNAGI_CHECK(false)`).

#### `close_cancels_zero_copy_writes_on_a_direct_descriptor`
`FileMode::Fixed` ile aynı (direct descriptors; soketin normal bir FD'si olmadığı için üzerinde `setsockopt` kullanılamaz; koddaki yorum halkanın bunu kapatmadan hemen önce sıfırladığını söyler). Akışı almak için gerçek bir `Listener` kullanır. `next_tick` içinde akış sıfırlanır ve loop durdurulur; iki `run` çağrısı. 3 callback, tamponlar geri.

#### `loop_can_die_with_a_retired_write`
Sıfır kopyalı 16 MiB'lık bir yazma ile normal bir yazma kuyruğa alınır, sonra akış yok edilir ve loop durdurulur, ve `Loop` retired işlemler hâlâ beklerken yok edilir. Yazmaya callback olarak `{}` verilir (boş callback'e izin verilir). Çökmemelidir.

#### `stream_can_move_while_working`
`on_recv` kuruluyken `Stream`, `std::optional` içine taşınır. Callback `moved`'u kullanır. 1 parça sayılır, sonra akış sonunda kapanır.

#### `shutdown_comes_after_all_writes`
4 MiB yazar, sonra `shutdown(callback)` (gönderme tarafının yarım kapatılması). Karşı taraf sona kadar okur ve `data.size() + 1` bayt istenmesini ama tam olarak `data` alınmasını bekler: kayıp bayt yok ve son erken değil. Callback `status.has_value()`, `finished == 1`. `Normal` ve `Zctx` için.

#### `shutdown_keeps_receiving`
`shutdown` sonrasında karşı taraf akış sonunu görür (`read` 0 döndürür) ama yine de gönderebilir; akış "still open"ı alır. Yani shutdown yalnızca gönderme tarafını kapatır.

#### `write_after_shutdown_fails`
`shutdown()` sonrası `write("late")` `EPIPE` hatası alır.

#### `stream_can_close_in_shutdown_callback`
Akışı kendi shutdown callback'i içinde yok etmek güvenlidir; `on_recv` callback'i hiç çalışmaz.

#### `pending_bytes_follow_the_queue`
`pending_bytes()` 0'dır, iki adet 1 MiB yazmadan sonra `2 * blob.size()` olur, okuyucu boşalttıktan ve loop çalıştıktan sonra yine 0 olur. Kuyruğa alınmış ama henüz bitmemiş baytları sayar.

#### `full_queue_drains_once_at_low_limit`
`set_write_limits(3 << 20, 1 << 20)` (yüksek = 3 MiB, düşük = 1 MiB). `on_drain` callback'i kaydedilir. Üç adet 1 MiB yazma `writable()`'ı true tutar. Dördüncüsü `writable()`'ı false yapar (kuyruk yüksek limiti geçti). Beşincisi hâlâ kabul edilir. Karşı taraf okuduktan sonra `on_drain` tam olarak bir kez tetiklenir ve içinde `writable()` true, `pending_bytes() <= 1 MiB` olur. Yani: geri basınç (backpressure), `writable()` yüksek limitin üstünde false olur ve drain düşük limite inildiğinde tetiklenir.

#### `failed_queue_is_not_counted`
Önce karşı taraf kapatılır. Limitlerle (1 MiB, 512 KiB) iki adet 1 MiB yazma `writable()`'ı false yapar. Loop sonrasında yazmalar başarısız olmuştur ve `pending_bytes() == 0` ve `writable()` yine true'dur. Başarısız yazmalar sayımdan çıkarılmalıdır.

#### `zero_copy_falls_back_when_locked_memory_runs_out`
Halka var olduktan sonra `RLIMIT_MEMLOCK`'ı 1024'e ayarlar. 4 MiB'lık bir `Zctx` yazması yine de tam sayıyla bitmelidir (sayfaları kilitleme başarısız olduğunda normal kopyalı gönderime geri döner). Limit geri yüklenir. Veri eşittir.

#### `paused_recv_leaves_bytes_in_the_kernel`
64 KiB alındıktan sonra `pause_recv()`; 200 ms sonraki bir zamanlayıcı `recv_paused()`'ı, verinin tamamının gelmediğini kontrol eder ve `resume_recv()` çağırır. Duraklatılmışken yalnızca zaten yolda olan sonuçlara izin verilir (kontrol fazladan `buffer_count * buffer_size` bayta kadar izin verir). Toplam 8 MiB, çekirdek tamponu dolduğunda yazıcı thread bloklanır. Sonuç veriye eşit, tamponlar geri, `resumed` true. Duraklatmanın göndericiye TCP geri basıncı olduğunu gösterir.

#### `resume_before_the_cancel_lands_loses_nothing`
Her parçada `pause_recv()` sonra hemen `resume_recv()` çağırır. Duraklatma çekirdek alımını iptal eder; iptal sonucu daha sonra gelir. Test, bu iptal gelmeden önce devam ettirmenin veri kaybettirmediğini ve hata bildirmediğini (`errors == 0`) kanıtlar. 256 KiB.

#### `parked_recv_can_pause_and_resume`
Halka kurur (park edilmiş), sonra `next_tick` içinde test duraklatır (akışı tampon bekleyenler kuyruğundan çıkarır), tutulan tamponları kopyalar, `recv_paused()`'ı kontrol eder ve devam ettirir. 32 KiB, `kTinyRing`.

#### `paused_stream_can_be_closed`
Bir parçadan sonra akış duraklar. Duraklatılmış bir alım çekirdekte beklemede olmadığı için `loop.run()` döner. `recv_paused()` true'dur. Sonra akış yok edilir, tekrar `run`, tamponlar geri.

### `Tsunagi/tests/net/udp_test.cpp` — `tsunagi::net::udp::UdpSocket` testleri

Bir `UdpSocket` datagram alır: `RecvResult`, `data` (bir `Buffer`), `from` (bir `Address`) ve `truncated` (paket tampondan büyükse true) içeren bir `Datagram` taşır. `send_to(data, address, callback, WriteMode)` ile gönderir. `Stream` gibi, `set_write_limits`, `on_drain`, `pending_bytes`, `writable` işlevlerine sahiptir.

Yerel sabitler: `kSmallLoop` (16 x 2048), `kShortBuffers` (16 x 256), `kTinyRing` (4 x 512). Yardımcılar: `error_of` ve `Address("127.0.0.1", port_of(fd))` oluşturan `local(int fd)`.

#### `multishot_gets_packets_and_senders`
Loopback'e bağlı bir istemci soketi 10 paket gönderir. Her callback `packet<i>` metnini (böylece sıra korunur), `from.ip() == "127.0.0.1"`, `from.port() == port_of(client)` ve `truncated == false` olduğunu kontrol eder. 10'dan sonra kapanır. Tamponlar geri.

#### `empty_packet_is_not_an_error`
Sıfır baytlık bir datagram, `data.empty()` olan bir başarı olarak gelir.

#### `binary_payload_is_kept`
`"a\0b\0c"` (içinde sıfır baytları olan 5 bayt) değişmeden gelir.

#### `big_packets_are_truncated`
256 baytlık tamponlara 1000 baytlık bir paket, hem `RecvMode::Multishot` hem `Single` modunda: `truncated` true ve `data.size() <= buffer_size`.

#### `single_recv_gets_the_sender`
`RecvMode::Single`, callback içinde yeniden kurma ile. Sıfırdan farklı bir gönderici portuyla sırayla "one" sonra "two" alır.

#### `sends_arrive_in_order`
50 `send_to` çağrısı (`Normal` sonra `Zctx`). Tüm callback'ler başarılıdır (`sent == 50`) ve paketler sırayla gelir. Dizeler gönderilene kadar canlı kalsın diye bir `std::deque` içinde tutulur.

#### `received_buffer_can_be_sent_back`
Sunucu `std::move(packet->data)`'yı doğrudan `packet->from` adresine geri gönderir (alma tamponunun sıfır kopyalı yeniden kullanımı), callback `{}` ile. İstemci "ping"i almalıdır. Sonunda tüm tamponlar geri.

#### `failed_send_does_not_stop_the_next`
70000 baytlık bir datagram UDP için çok büyüktür: callback `EMSGSIZE` alır. Sonraki küçük gönderim yine de başarılı olur.

#### `wrong_calls_fail`
İkinci `on_recv` `EALREADY` fırlatır. `close()` sonrası `on_recv` ve `send_to` `EBADF` fırlatır.

#### `hoarded_buffers_park_the_recv`
4 tamponlu halka, 12 paket gönderilir, callback her `Datagram`'ı tutar (`held`). Başta yalnızca 4 tanesi gelir (`held.size() == 4`). Sonra test döner: metinleri kopyala, `held`'i temizle (tamponları serbest bırakır), `loop.run()`, hiçbir şey tutulmayana kadar. 12'sinin hepsi sırayla gelmelidir. Soketten 12. callback'ten sonra kapanması istenmişti.

#### `parked_socket_can_be_closed`
2 tamponlu halka, 4 paket, 2 datagram tutulurken soket yok edilir. `held.clear()` ve `run` sonrasında 2 tampon geri.

#### `close_finishes_send_callbacks`
Port 9'a (discard) iki `send_to`, sonra soket `run`'dan önce yok edilir. İki callback da çağrılır; ikincisi `ECANCELED` alır (birincisi başarılı veya başarısız olabilir: test bunu kontrol etmez).

#### `destroyed_socket_ends_run`
Kurulu bir alımı ve kuyruğa alınmış bir gönderimi olan soket yok edilir. `run` döner, alma callback'i hiç çağrılmaz, tamponlar geri.

#### `socket_can_die_in_its_callback`
`on_recv` içinde `socket.reset()` güvenlidir (soket bir `std::unique_ptr<UdpSocket>` içinde tutulur).

#### `socket_can_move_while_receiving`
Kurulumdan sonra `std::optional` içine taşınır; callback `moved`'u kapatır. Sayı 1.

#### `an_error_doesnt_end_a_multishot_recv`
Kimsenin dinlemediği bir porta bir paket gider ve çekirdek sokete sonraki recv'iyle `ECONNREFUSED` verir. Callback hatayı bir kez alır, sonra orada biri dinlemeye başlar ve bir paket gönderir: aynı `on_recv` onu duyar. Hiçbir şey gelmezse bir zamanlayıcı testi 5 saniye sonra bitirir.

#### `incremental_buffers_need_single_recv`
`BufferMode::Incremental` ile, sade `on_recv` (varsayılan multishot) `ENOTSUP` fırlatır. Orada yalnızca `RecvMode::Single`'a izin verilir. Bu, `modes_test::packets`'ın yaptığıyla uyumludur.

#### `ipv6_packets_go_both_ways`
İki V6 soketi; sunucu `from.v6()` ve `from.ip() == "::1"` olduğunu kontrol eder ve `std::move(packet->data)`'yı geri yansıtır. Her iki alma modunda.

#### `dual_socket_answers_ipv4`
Dual soket bir IPv4 paketi alır; gönderici adresi IPv4-eşlenmiş biçimde `"::ffff:127.0.0.1"` olarak görünür ve cevap yine de IPv4 istemcisine ulaşır.

#### `pending_bytes_follow_the_sends`
`set_write_limits(2500, 500)`, `on_drain` sayacı. İki adet 1000 baytlık gönderim: `pending_bytes() == 2000`, `writable()` true. Üçüncüsü 3000 yapar, `writable()` false. `run` sonrasında: `pending_bytes() == 0`, tam olarak bir drain.

### `Tsunagi/tests/support/loop.cpp` — `open_loop`, yeniden denemeli bir Loop

`support/loop.hpp` içinde bildirilen fonksiyonu uygular. `modes_test.cpp` tarafından kullanılır (ve muhtemelen başka bölümlerdeki diğer test dosyaları tarafından; grep bu bölümde `modes_test.cpp`'yi gösterir). Var olma sebebi: çekirdek eski bir halkanın kilitli belleğini halka kapatıldıktan biraz sonra serbest bırakır. Art arda 32 birleşimle, yeni bir `Loop` kısa süre `ENOMEM` ile başarısız olabilir.

#### `kRetries`
`300`.

#### `kRetryUs`
`10000` (10 ms). Birlikte: yaklaşık 3 saniyeye kadar bekleme.

#### `tsunagi::test::open_loop(const LoopOptions &options)`
`std::unique_ptr<Loop>` döndürür. `std::make_unique<tsunagi::Loop>(options)`'ı en fazla `kRetries` kez dener. `std::system_error` fırlatırsa hatanın `ENOMEM` olduğunu kontrol eder (başka herhangi bir hata `TSUNAGI_CHECK` ile testi sonlandırır) ve `kRetryUs` kadar uyur. Her deneme başarısız olursa `tsunagi::test::skip("ulimit -l stays full")` çağırır; bu `Skipped` fırlatır ve harness `skip <name>: ...` yazdırıp devam eder. Atlanan test başarısızlık değildir. Yan etki: halka oluşturmak kullanıcının `ulimit -l` değerinden kilitli bellek alır.

## Ayarlar, sabitler ve limitler

| Ad | Değer | Anlamı |
|---|---|---|
| `kSmallLoop` (listener, socket, udp, stream) | entries 64, 16 tampon; 2048 bayt (listener/socket/udp) veya 1024 bayt (stream) | varsayılan test loop'u |
| `kTinyRing` (stream) | 64 entry, 4 tampon x 1024 | tampon halkasını kurutur |
| `kTinyRing` (udp) | 64 entry, 4 tampon x 512 | UDP için aynısı |
| `kShortBuffers` (udp) | 16 tampon x 256 | kırpmayı (truncation) zorlar |
| `kBigLoop` (stream) | 256 entry, 64 tampon x 4096 | toplu trafik testleri |
| modes_test temel seçenekleri | entries 256, 64 x 4096, fixed_files 4096, write_small 16, write_medium 2, write_large 0 | 32 birleşimli çalıştırma için |
| `kRetries` / `kRetryUs` (loop.cpp) | 300 / 10000 us | `open_loop` yeniden denemesi |
| FD testlerinde `RLIMIT_NOFILE` | 4096 | tüm FD'leri doldurmak için düşürülür |
| sıfır kopya geri dönüş testinde `RLIMIT_MEMLOCK` | 1024 | gönderim sayfalarını kilitleme başarısız olsun diye küçük |
| testte TCP keep-alive | idle 42, interval 7, count 3 | stream seçeneklerinde kontrol edilir |
| testlerdeki yazma limitleri | (3 MiB, 1 MiB), (1 MiB, 512 KiB), (2500, 500) | yüksek ve düşük su işaretleri (water mark) |
| CMake test zaman aşımı | 120 sn, `RUN_SERIAL` | çalıştırılabilir dosya başına |

## Dikkat edilmesi gerekenler

- `TSUNAGI_CHECK` ilk başarısızlıkta tüm çalıştırılabilir dosyayı sonlandırır. Başarısız testler devam etmez.
- Harness her testten sonra FD sayısını kontrol eder. Bir FD sızdıran test, tüm kontroller geçse bile başarısız olur. Ham FD'leri kapatın (`pair.client`, `client`, dosyalar).
- Testler tek tek çalışmalıdır (`RUN_SERIAL`): halkalar ve sıfır kopya gönderimler kullanıcının `ulimit -l` değerini paylaşır.
- Bir Tsunagi nesnesini yok ettikten veya `close()` ettikten sonra, iptal edilen işlemler bitsin diye bir kez daha `loop.run()` çağırın; aksi halde callback'ler ve tamponlar hâlâ beklemededir. Birçok test böyle bir `run` ile biter.
- Tampon sayıları: alım yapan testlerin sonunda her zaman `loop.buffers().available() == buffer_count` kontrol edin. Testin tuttuğu Datagram/`Buffer`'lar önce temizlenmelidir.
- Bir yazmanın dizenin bir görünümünü (view) tuttuğu yerlerde `std::vector` değil `std::deque<std::string>` kullanılır; vektör elemanları taşıyabilir.
- `many_listeners_work_together` içinde `listeners.reserve(3)` gereklidir, çünkü callback'ler vektöre indeksle erişir.
- `setrlimit` değiştiren testler onu geri yüklemelidir, kontrolün sorunsuz geçtiği yollarda da; bir kontrol abort ederse süreç zaten sona erer.
- Incremental tampon modu multishot alım kullanamaz (`ENOTSUP`). Tüm modlar için yazılan kod (`modes_test.cpp` gibi) `RecvMode::Single`'ı seçmeli ve yeniden kurmalıdır.
- Zamana dayalı kontroller vardır (bir karşı tarafı kapattıktan sonra `usleep(10000)`, 100 ms'lik bir poll, 200 ms'lik bir zamanlayıcı). Yavaş makineler yanlış başarısızlık vermesin diye yazılmışlardır, ama çok yüklü bir makine kararsız (flaky) olabilir. `shared_udp_port_gets_packets_on_every_socket` çekirdeğin hash'lemesine bağlıdır.
- `stream_test.cpp` ve `modes_test.cpp` içindeki `echo`, farklı dosyalarda aynı adı taşıyan iki ayrı fonksiyondur.
- Bir test adı dosyalar arasında iki kez geçer (`wrong_calls_fail`, `hoarded_buffers_park_the_recv`); ayrı çalıştırılabilir dosyalardır, bu yüzden sorun yoktur, ama `argv[1]` ad filtresi çalıştırılabilir dosya başınadır.

## Nasıl değiştirilir

1. **Mevcut bir sınıf için yeni test ekleme.** O sınıfın dosyasını açın (`Stream` için `stream_test.cpp`, `UdpSocket` için `udp_test.cpp`, `Listener` için `listener_test.cpp`, adres/taşıma/kapatma için `socket_test.cpp`). Sonuna `TSUNAGI_TEST(my_new_behavior) { ... }` ekleyin. `Loop loop(kSmallLoop);` oluşturun, `socket_pair()` veya `Listener::listen(loop, 0)` kullanın, callback'leri kurun, `loop.run()` çağırın, sonuçları kontrol edin ve her ham FD'yi kapatın. Kayıt adımı gerekmez: makro testi `main`'den önce kaydeder.
2. **Yeni test çalıştırılabilir dosyası ekleme.** `Tsunagi/tests/<folder>/name_test.cpp` oluşturun ve `Tsunagi/tests/CMakeLists.txt` içine `tsunagi_add_test(name_test <folder>/name_test.cpp)` ekleyin. `tsunagi_test_support`'a (harness, ağ yardımcıları, `open_loop`) otomatik olarak bağlanır.
3. **Mod matrisine yeni bir motor seçeneği ekleme.** `LoopOptions`'a yeni bir enum eklenirse, `every_mode_combination_works` içine bir iç içe `for` daha ekleyin ve `modes_test.cpp` içindeki `run_all({...})` başlatıcısında ayarlayın. Birleşimlerin çarpıldığını unutmayın (şimdi 32).
4. **Yeni yazma modu ekleme.** `run_all` içindeki listeye ekleyin (`echo` her mod için çalışır) ve `stream_test.cpp` içine bir `echo_keeps_data_in_<mode>_mode` testi ve `writes_keep_their_order` gibi bir sıra testi ekleyin. UDP için `udp_test.cpp` içindeki `sends_arrive_in_order` ve `received_buffer_can_be_sent_back` döngülerine ekleyin.
5. **Kilitli bellek için yeniden denemeyi değiştirme.** `Tsunagi/tests/support/loop.cpp` içindeki `kRetries` ve `kRetryUs` değerlerini düzenleyin. Tek süreçte çok sayıda loop oluşturan testlerde `Loop loop(...)` yerine `open_loop` kullanın.
