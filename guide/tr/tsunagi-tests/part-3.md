# tsunagi-tests — bölüm 3: test destek kütüphanesi (`tests/support`)

## Bu bölüm nedir

Tsunagi, Ansekai backend'inin io_uring tabanlı ağ motorudur (Ansekai oyun backend ürünüdür; Tsunagi onun en alt katmanıdır, Linux io_uring çekirdek arayüzünü kullanarak soketler ve dosyalar üzerinden bayt taşır). Tsunagi'nin her testi kendi başına küçük bir programdır. Bu programların hepsi aynı yardımcılara ihtiyaç duyar: testleri kaydetmenin ve çalıştırmanın bir yolu, bir kontrol başarısız olunca durmanın bir yolu, birkaç soket yardımcısı ve bir `Loop`'u (tek bir io_uring halkasına sahip olan ve tüm callback'lerini çalıştıran Tsunagi nesnesi) güvenli biçimde açmanın bir yolu.

Bu bölüm o yardımcılardır. `support/test.cpp`, `support/net.cpp`, `support/loop.cpp` ve `support/big_buffer.cpp` dosyalarından derlenen, `tsunagi_test_support` adlı küçük bir statik kütüphanedir. gtest gibi bir test çatısı (framework) yoktur. "Çatı", bir test tanımlayan bir makro, bir koşulu kontrol eden bir makro ve her şeyi çalıştıran bir `main` fonksiyonundan ibarettir.

Destek kütüphanesinin gözden kaçması kolay önemli bir görevi daha vardır: her testten sonra sürecin dosya tanımlayıcı (FD, file descriptor; çekirdeğin açık dosyalara ve soketlere verdiği numaralar) sızdırmadığını kontrol eder. Böylece projenin her testi bedavaya bir FD sızıntı kontrolü alır.

## Baştan sona nasıl çalışır

```
test file (e.g. core/loop_test.cpp)
  TSUNAGI_TEST(name) { ... }          -> a static Registration object
        |                                 runs before main() and pushes {name, function}
        v                                 into a function-local static vector
main() in support/test.cpp
  for each registered test (optionally filtered by argv[1] substring):
      before = open_fds()
      try { test.function() }
      catch (Skipped)  -> print "skip name: reason", go to next test
      TSUNAGI_CHECK(fds_are_back(before))   (waits up to ~100 ms for the kernel)
      print "ok   name"
```

Başarısız bir `TSUNAGI_CHECK`, stderr'e `file:line: check failed: expression` yazar ve `std::abort()` çağırır. Yani ilk hata tüm çalıştırılabilir dosyayı (binary) bitirir. Normal biçimde dönen bir binary, her testin geçtiği ya da atlandığı anlamına gelir.

CMake (`tests/CMakeLists.txt`), `tsunagi_add_test(name source)` fonksiyonuyla her test dosyası için bir çalıştırılabilir dosya üretir. Her biri, `tsunagi` ve `Threads::Threads` ile bağlanan `tsunagi_test_support`'a bağlanır. `tests` dizini PUBLIC bir include dizinidir; bu yüzden test dosyaları `#include "support/test.hpp"` yazar. Her test `TIMEOUT 120` ve `RUN_SERIAL TRUE` ile çalışır, çünkü halkalar ve zero copy gönderimler kullanıcının `ulimit -l` değerini (kilitli bellek sınırı) paylaşır ve birlikte çalışan testler bunu birbirinden alırdı.

Bir testte tipik kullanım:

```cpp
#include "support/loop.hpp"
#include "support/net.hpp"
#include "support/test.hpp"

TSUNAGI_TEST(echo_works)
{
    auto loop = tsunagi::test::open_loop(options);   // may skip the test
    auto [client, server] = tsunagi::test::socket_pair();
    tsunagi::test::write_all(client, "hi");
    TSUNAGI_CHECK(tsunagi::test::read_all(server, 2) == "hi");
    ::close(client); ::close(server);                // must close, or the FD check aborts
}
```

Tek bir test binary'sini filtreyle çalıştırırsınız: `./loop_test some_name` yalnızca adında `some_name` geçen testleri çalıştırır (`strstr` ile yapılan düz bir alt dize araması).

## Dosyalar

### `tests/support/loop.hpp` — `open_loop`'u bildirir

Tek fonksiyonlu bir başlık dosyası. `tsunagi/core/loop.hpp` (`LoopOptions` ve `Loop` için gerekir) ile `<memory>` (`unique_ptr` için) dosyalarını include eder. Başlıktaki yorum neden var olduğunu açıklar: çekirdek eski halkaların kilitli belleğini biraz geç serbest bırakır, bu yüzden yeni bir loop kısa süre açılamayabilir. `ulimit -l` dolu kalırsa test atlanır, çünkü kullanıcının başka programları onu tutuyor olabilir.

#### `std::unique_ptr<tsunagi::Loop> tsunagi::test::open_loop(const tsunagi::LoopOptions &options)`

- Ne yapar: verilen seçeneklerle bir `Loop` oluşturur ve onu bir `unique_ptr` içinde sahipliğiyle döndürür.
- Neden: kilitli bellek bütçesi yeni yok edilmiş halkalar tarafından hâlâ kullanılıyorsa (çekirdek bu belleği gecikmeyle geri verir) düz bir `Loop` kurucusu `ENOMEM` ile `std::system_error` fırlatabilir. Testler arka arkaya çalıştığı için bu, testlerin rastgele başarısız olmasına yol açardı.
- Parametreler: `options`, doğrudan `Loop` kurucusuna geçirilen bir `LoopOptions`.
- Döndürdüğü: loop. Asla null dönmez. Loop açamazsa hiç dönmez, testi atlar.
- Yan etkiler: bir io_uring halkası oluşturur (çekirdek belleği, FD'ler). Beklerken uyur.
- Çağıranlar: test dosyalarında 9 çağrı (core, net ve fs testleri).
- Sınır durumlar: aşağıda `loop.cpp` içindeki tanıma bakın.

### `tests/support/loop.cpp` — `open_loop`'un arkasındaki yeniden deneme döngüsü

`kRetries` ve `kRetryUs` sabitlerini ve fonksiyonu tanımlar. `usleep` için `unistd.h`, `ENOMEM` için `cerrno` ve `system_error` dosyalarını include eder.

#### `constexpr int kRetries = 300`

`open_loop`'un loop oluşturmayı kaç kez deneyeceği.

#### `constexpr int kRetryUs = 10000`

Denemeler arasındaki uyku süresi, mikrosaniye cinsinden (10 ms). Yani en uzun bekleme yaklaşık 300 x 10 ms = 3 saniyedir.

#### `tsunagi::test::open_loop(...)` (tanım)

Adımlar:
1. En fazla `kRetries` kez tekrarla: `std::make_unique<tsunagi::Loop>(options)` dene, çalışırsa döndür.
2. Bir `std::system_error` fırlatılırsa `TSUNAGI_CHECK(error.code().value() == ENOMEM)` yapılır. Başka herhangi bir hata kodu gerçek bir hatadır, bu yüzden test binary'si hemen abort eder. Yalnızca `ENOMEM` "sonra tekrar dene" sayılır.
3. 10 ms uyu ve tekrar dene.
4. Tüm denemelerden sonra `tsunagi::test::skip("ulimit -l stays full")` çağır. `skip` `[[noreturn]]`'dür (exception fırlatır), bu yüzden fonksiyonun ondan sonra return'ü yoktur ve derleyici şikâyet etmez.

Bilinmesi gerekenler: `std::system_error` olmayan hatalar (örneğin `Loop` kurucusundan gelen başka bir exception türü) yakalanmaz ve programı bitirir. Atlama bir başarısızlık değildir: `main` `skip <name>: ulimit -l stays full` yazar ve devam eder.

### `tests/support/big_buffer.hpp`, `big_buffer.cpp` — `BigBuffer`, 4 GiB'den uzun bir tampon

64 MB'lık tek bir `memfd`'yi art arda 65 kez eşler, böylece 4,06 GiB adres yalnızca 64 MB bellek ister. Bir yere yazılan bayt her kopyada görünür. `data()` başlangıcı, `view()` tamamı, `kSize` uzunluğudur. `fs_test.cpp` ve `stream_test.cpp` bunu 32 bite sığmayan uzunlukları test etmek için kullanır. Yıkıcı eşlemeyi kaldırır ve memfd'yi kapatır.

### `tests/support/net.hpp` — soket yardımcılarını bildirir

`cstddef`, `cstdint`, `string`, `string_view` dosyalarını include eder. `tsunagi::test` ad alanında bir struct ve dokuz fonksiyon içerir. Tüm yardımcılar bilerek ham POSIX soketleri kullanır: Tsunagi ile dışarıdan konuşurlar, böylece Tsunagi'deki bir hata test yardımcısında saklanamaz. Yalnızca IPv4 loopback (127.0.0.1) kullanırlar; `::1` kullanan `connect_to_v6` bunun dışındadır.

#### `struct SocketPair { int client; int server; }`

Ham FD olarak iki bağlı TCP soketi. `client` bağlanan taraftır, `server` kabul edilen (accept) taraftır. Çağıran ikisinin de sahibidir ve kapatmalıdır (açık kalırlarsa `main`'deki FD kontrolü abort eder).

#### `int open_fds()`

Burada bildirilir, `net.cpp` içinde tanımlanır. Bu sürecin açık FD'lerini sayar. `test.cpp` içindeki `main` tarafından kullanılır (depodaki tek çağıran).

#### `uint16_t port_of(int fd)`

Bir soketin bağlı olduğu yerel portu verir. Bir test port 0'a bind ettiğinde (çekirdek boş bir port seçer) hangisini aldığını öğrenmesi gerektiğinde gerekir. Testlerde 49 çağrı.

#### `int connect_to(uint16_t port)`

`127.0.0.1:port` adresine bloklayan bir TCP istemcisi açar ve FD'sini döndürür. 22 çağrı.

#### `int connect_to_v6(uint16_t port)`

Aynısı, IPv6 loopback `::1` üzerinden. 3 çağrı (dual stack dinleyici testleri).

#### `SocketPair socket_pair()`

"Tsunagi olmadan" bir TCP bağlantısı kurar: test süreci kendi başına dinler, bağlanır ve kabul eder. Bir test bir ucu Tsunagi'ye (`Stream`/`Socket` olarak) verip diğer ucu uzak eş (remote peer) olarak elinde tutmak istediğinde kullanılır. 47 çağrı, `port_of`'tan sonra en çok kullanılan yardımcı.

#### `void write_all(int fd, std::string_view data)`

Bloklayan `write` çağrılarıyla tüm dizeyi yazar. 25 çağrı.

#### `std::string read_all(int fd, std::size_t size)`

`size` bayt gelene ya da bağlantı bitene kadar okur. 14 çağrı.

#### `void send_packet(uint16_t port, std::string_view data, int fd = -1)`

`127.0.0.1:port` adresine tek bir UDP datagramı gönderir. `fd` verilirse o soket kullanılır (böylece kaynak port paketler arasında aynı kalır). 11 çağrı (udp testleri).

#### `std::string random_bytes(std::size_t size, unsigned seed = 1)`

`size` kadar sözde rastgele bayt döndürür. Aynı seed aynı baytları verir, böylece bir test veriyi bir tarafta üretip karşılaştırmak için öbür tarafta yeniden üretebilir. 32 çağrı.

### `tests/support/net.cpp` — soket yardımcılarının gerçekleştirimi

Soketler için sistem başlıklarını (`arpa/inet.h`, `fcntl.h`, `netinet/in.h`, `sys/socket.h`, `unistd.h`) ve `<random>` dosyasını include eder. Ayrıca `TSUNAGI_CHECK` için `support/test.hpp` dosyasını include eder. Yardımcı fonksiyonlar hata kodu döndürmez: `TSUNAGI_CHECK` ile kontrol ederler, yani herhangi bir soket hatasında test binary'si bir mesajla abort eder. Bu, testleri kısa tutar.

#### `constexpr int kMaxCheckedFd = 4096`

`open_fds`'in ne kadar uzağa baktığı. 0'dan 4095'e kadar olan FD numaraları kontrol edilir. 4096 ve üzerindeki bir FD sızıntı kontrolüne görünmez.

#### `sockaddr_in local_address(uint16_t port)` (anonim ad alanı, özel)

Verilen port ile `127.0.0.1` (`INADDR_LOOPBACK`) için bir IPv4 adresi kurar; `htonl` ve `htons` ile ağ bayt sırasına çevirir. `connect_to`, `socket_pair` ve `send_packet` tarafından kullanılır. Port 0 ile "herhangi bir boş port"a bind etmek için kullanılır.

#### `int tsunagi::test::open_fds()`

FD 0..4095 arasında döner ve `fcntl(fd, F_GETFD)` değerinin -1 dönmediği (FD'nin açık olduğu anlamına gelir) FD'leri sayar. `count += (... != -1)` ifadesi 1 ya da 0 ekler. Maliyet: 4096 sistem çağrısı, bir test için sorun değil. Sınır durum: kontrol, stdin/out/err ve sürecin sahip olduğu her halkanın ya da thread'in FD'leri dahil, açık olan her şeyi sayar; bu yüzden yalnızca öncesi/sonrası karşılaştırması olarak anlam taşır.

#### `uint16_t tsunagi::test::port_of(int fd)`

`getsockname` çağırır ve portu host bayt sırasında (`ntohs`) döndürür. `getsockname` başarısız olursa abort eder. `sockaddr_in` okur, bu yüzden IPv4 soketleri için tasarlanmıştır (IPv6 soketinde port alanı `sockaddr_in6` içinde aynı ofsette durur, ama kod bilerek buna dayanmaz: (belirsiz: testlerin bunu IPv6 soketlerinde çağırıp çağırmadığı)).

#### `int tsunagi::test::connect_to(uint16_t port)`

Bir `SOCK_STREAM` soketi oluşturur, loopback'e `connect` yapar ve sonucun 0 olduğunu kontrol eder. `socket` çağrısının kendisinin çalışıp çalışmadığını kontrol etmez. Bağlı FD'yi bloklayan modda döndürür. Portta kimse dinlemiyorsa `connect` başarısız olur ve binary abort eder.

#### `int tsunagi::test::connect_to_v6(uint16_t port)`

Aynısı, `AF_INET6` ve `in6addr_loopback` (`::1`) ile. Adres struct'ı fonksiyonun içinde kurulur.

#### `tsunagi::test::SocketPair tsunagi::test::socket_pair()`

1. Bir dinleyici soket oluşturur ve loopback port 0'a bind eder.
2. Backlog 1 ile `listen` yapar.
3. `connect_to(port_of(listener))` istemciyi oluşturur. Dinleyici zaten dinlediği için connect, `accept` çağrılmadan önce bile biter (çekirdek onu kuyruğa alır).
4. `accept` sunucu FD'sini verir (`>= 0` olduğu kontrol edilir).
5. Dinleyiciyi kapatır ve `{client, server}` döndürür.

Dinleyici FD sızdırmaz. Dinleyicide `SO_REUSEADDR` yoktur, port rastgele olduğu için bunun önemi yoktur. Sonuç soketleri bloklayandır.

#### `void tsunagi::test::write_all(int fd, std::string_view data)`

Döngü: `write`, `TSUNAGI_CHECK(written > 0)`, ardından `data.remove_prefix(written)`. Yani kısmi yazma ele alınır, hata ya da 0 yazma ise abort eder. Kapanmış bir eşe yazmak SIGPIPE üretir (kod `MSG_NOSIGNAL` kullanmaz) ve bu da süreci öldürür.

#### `std::string tsunagi::test::read_all(int fd, std::size_t size)`

`size` kadar sıfır baytlı bir dize oluşturur, dolana kadar içine okur. `read` 0 dönerse (eş kapattı) ya da negatif bir sayı dönerse durur. Sonra `resize(received)` yapar ve aldığını döndürür. Yani istenenden kısa bir dize "bağlantı erken bitti" demektir. Testler bunu bir bağlantının kapandığını kontrol etmek için kullanır. Veri gelmediği sürece bloklar, bu yüzden hiç gelmeyecek veriyi bekleyen bir test CMake zaman aşımına (120 saniye) kadar takılı kalır.

#### `void tsunagi::test::send_packet(uint16_t port, std::string_view data, int fd)`

`fd` `>= 0` ise onu kullanır, yoksa yeni bir UDP soketi oluşturur. Loopback'e `sendto` yapar, ardından tüm datagramın gönderildiğini `TSUNAGI_CHECK` ile kontrol eder. Soketi yalnızca kendisi oluşturduysa kapatır. Not: çağıranın verdiği soketi asla kapatmaz.

#### `std::string tsunagi::test::random_bytes(std::size_t size, unsigned seed)`

`seed` ile tohumlanmış `std::mt19937` kullanır ve bir dizeyi `static_cast<char>(generator())` ile (her sayının düşük 8 biti) doldurur. Aynı seed ve aynı boyut, her çalıştırmada aynı baytları verir. İki tamponun farklı olması gerekiyorsa farklı seed'ler kullanın.

### `tests/support/test.hpp` — küçük test çatısının başlık dosyası

Makrolar için `cstdio` ve `cstdlib` dosyalarını include eder.

#### `TSUNAGI_CHECK(condition)` (makro)

Tek bir ifade gibi çalışsın diye `do { ... } while (false)` içine sarılmıştır. Koşul yanlışsa stderr'e `file:line: check failed: <condition text>` yazar ve `std::abort()` çağırır. `NDEBUG`'a bağlı değildir, yani release derlemelerinde de çalışır (`assert`'ten farklı olarak). Stack'i çözmez (unwind): hiçbir yıkıcı çalışmaz ve sonraki testler çalışmaz. Bir testte `TSUNAGI_CHECK` olmayan her şey de (kimsenin yakalamadığı bir fırlatılmış exception gibi) binary'yi bitirir.

#### `TSUNAGI_TEST(name)` (makro)

Üç parçaya açılır: bir ileri bildirim `static void name();`, bir statik `tsunagi::test::Registration name##_registration(#name, name);` ve tanımın başı `static void name()`. Gövdeyi makronun hemen arkasına süslü parantez içinde yazarsınız. Statik nesne kurucusunu `main`'den önce çalıştırır ve bu testi listeye koyar. Test adı tanımlayıcıdan üretilen bir dizedir, bu yüzden geçerli bir C++ adı olmalı ve kendi dosyasında benzersiz olmalıdır. Testler nesnelerin oluşturulma sırasıyla çalışır; bu, dosyadaki sıradır (tek bir çeviri biriminde, translation unit). `main` destek kütüphanesindedir ve her test çalıştırılabilir dosyasının tek bir test kaynağı vardır, yani sıra kaynak sırasıdır.

#### `using TestFunction = void (*)()`

Bir testin türü: argümansız ve sonuçsuz düz bir fonksiyon.

#### `class Registration`

Tek kurucusu `Registration(const char *name, TestFunction function)` olan bir sınıf. Üyesi yoktur. Kurucu yalnızca testi listeye ekler. `test.cpp` içinde tanımlanır. İsim işaretçisi olduğu gibi saklanır (kopyalanmaz); bu sorun değildir çünkü bir dize sabitinden (string literal) gelir.

#### `[[noreturn]] void skip(const char *reason)`

Çalışan testi atlanmış olarak bitirir. Testin ihtiyaç duyduğu bir şeyden yoksun makineler için (huge page'ler, yeterli kilitli bellek). Çağıranlar: `open_loop` ve `core/buffer_test.cpp` içinde iki yer (huge page havuzu boş, çekirdekte huge page yok, havuz istekten büyük).

### `tests/support/test.cpp` — kayıt defteri, skip ve `main`

`support/test.hpp`, `support/net.hpp` (`open_fds` için), `unistd.h`, `cstring`, `iostream`, `vector` dosyalarını include eder.

#### `constexpr int kFdRetries = 100`

FD'lerin çekirdek tarafından kapatılmasını beklerken yapılan kontrol sayısı.

#### `constexpr int kFdRetryUs = 1000`

Kontroller arasındaki bekleme, 1 ms. Yani bekleme en fazla yaklaşık 100 ms'dir. Yorum, çekirdeğin bir halkanın dosyalarını biraz geç kapattığını söyler (bir io_uring halkası, halka FD'si kapatıldıktan sonra bir çekirdek işçisi tarafından sökülür).

#### `struct Test { const char *name; TestFunction function; }` (özel)

Kayıtlı bir test.

#### `struct Skipped { const char *reason; }` (özel)

`skip` tarafından fırlatılan exception nesnesi. Düz bir struct'tır, `std::exception`'dan türemez; bu yüzden `catch (const std::exception &)` yazan bir test bir skip'i yutmaz. Bir testteki `catch (...)` onu yutardı, bu yüzden atlama yapabilecek kodun çevresinde bunu kullanmayın.

#### `std::vector<Test> &tests()` (özel)

Fonksiyon-yerel statik bir vector döndürür. Neden fonksiyon: farklı dosyalardaki statik nesneler belirli bir sırada oluşturulmaz ("static initialization order fiasco", statik başlatma sırası fiyaskosu). Fonksiyon içindeki bir statik ilk kullanıldığında oluşturulur, bu yüzden ilk `Registration` her zaman hazır bir liste bulur.

#### `bool fds_are_back(int before)` (özel)

En fazla `kFdRetries` kez: `open_fds() == before` ise true döndür, değilse `usleep(kFdRetryUs)`. Sayı hiç geri gelmezse false döndürür. "Küçük ya da eşit" kontrolü değildir: öncekinden düşük bir sayı da (test, başlamadan önce açık olan bir FD'yi kapattı) başarısız olur. Yani bir test açmadığı FD'leri kapatmamalıdır.

#### `Registration::Registration(const char *name, TestFunction function)`

`tests().push_back({name, function})` yapar. Program başlangıcında çalışır.

#### `void skip(const char *reason)`

`throw Skipped{reason}`. `main` içinde yakalanır.

#### `int main(int argc, char **argv)`

1. Tüm kayıtlı testler üzerinde döner.
2. `argv[1]` varsa ve test adı onu içermiyorsa (`strstr`), test sessizce atlanır (hiç çıktı yok).
3. `before = open_fds()` alır.
4. Testi `try` içinde çalıştırır. `Skipped` yakalanırsa `skip <name>: <reason>` yazar ve `continue` yapar. Atlanan bir testin FD kontrolü yapılmadığına dikkat edin (ondan önce `continue` eder), yani bir şeyler açıp sonra atlayan bir test kontrol edilmez.
5. `TSUNAGI_CHECK(fds_are_back(before))`, süreçte öncekinden hâlâ daha çok (ya da daha az) FD varsa abort eder.
6. `ok   <name>` yazar (`skip` ile hizalansın diye üç boşluk).
7. Döngüden sonra `main` 0 döndürür (örtük). Yani bazı `skip` satırlarıyla birlikte "çıkış kodu 0" bir geçiştir. Filtre hiçbir şeyle eşleşmezse de 0 ile çıkar ve hiçbir şey yazmaz.

Depoda yalnızca bir `main` vardır, burada; bu yüzden bir test dosyası kendi `main`'ini tanımlamamalıdır.

## Ayarlar, sabitler ve sınırlar

| Ad | Değer | Anlamı |
|---|---|---|
| `kMaxCheckedFd` (`net.cpp`) | 4096 | `open_fds` yalnızca 0..4095 FD numaralarına bakar |
| `kFdRetries` (`test.cpp`) | 100 | bir testten sonra FD kontrolünün deneme sayısı |
| `kFdRetryUs` (`test.cpp`) | 1000 us | FD kontrolleri arasındaki bekleme (toplam yaklaşık 100 ms) |
| `kRetries` (`loop.cpp`) | 300 | loop açmak için deneme sayısı |
| `kRetryUs` (`loop.cpp`) | 10000 us | loop denemeleri arasındaki bekleme (toplam yaklaşık 3 sn) |
| `TIMEOUT` (CMake) | 120 s | test çalıştırılabilir dosyası başına sınır |
| `RUN_SERIAL` (CMake) | TRUE | test çalıştırılabilir dosyaları asla aynı anda çalışmaz |
| `random_bytes` varsayılan seed | 1 | her çalıştırmada aynı baytlar |
| `send_packet` varsayılan `fd` | -1 | "geçici bir soket oluştur" demektir |
| Derleme seçenekleri | `-Wall -Wextra` | her test çalıştırılabilir dosyası için (destek kütüphanesi için değil) |

## Isıran şeyler

- Bir test açtığı her FD'yi kapatmalıdır (`socket_pair`, `connect_to`, `connect_to_v6` size ham FD'ler verir). Aksi halde `main` testten sonra `check failed: fds_are_back(before)` ile abort eder ve mesaj sizin testinizi değil `test.cpp`'yi gösterir (kontrolün satırı `main` içindedir; yazdırılan son `ok` satırı hangi testin öncesinde geldiğini gösterir).
- FD kontrolü numaraları değil sayıları karşılaştırır. Testten önce açık olan bir FD'yi kapatmak da onu bozar.
- 4096 ve üzerindeki FD'ler sayılmaz.
- `TSUNAGI_CHECK` tüm binary'yi abort eder. Başarısız olandan sonraki testler hiç çalışmaz.
- `skip` bir exception'dır. `catch (...)` olan kodun içinde çağırmayın ve başka bir thread'den çağırmayın (işleyicisi olmayan bir thread'den çıkan exception programı bitirir).
- Atlanan bir test FD sızıntısı için kontrol edilmez.
- `read_all` bloklar. Veri hiç gelmezse ve eş açık kalırsa, test 120 sn'lik CMake zaman aşımına kadar takılır.
- Zaten kapanmış bir eşe `write_all` yapmak SIGPIPE alır ve süreci öldürür.
- Kilitli bellek gerektiren testler (halkalar, zero copy gönderimler) seri çalışmalıdır. `RUN_SERIAL`'ı kaldırmayın.
- `open_loop` yalnızca `ENOMEM`'i "bekle" sayar. Başka bir hata kodu abort eder. Bu bilerek yapılmıştır, böylece gerçek sorunlar bir skip'in arkasında gizlenmez.
- Kayıt sırası: `tests()` içindeki fonksiyon-yerel statiği kullanın. Global bir vector bozulurdu, çünkü kayıtlar `main`'den önce çalışır.
- Filtre bir alt dize eşleşmesidir ve sessizdir; filtredeki bir yazım hatası hiçbir şey çalıştırmaz ve yine de 0 ile çıkar.

## Nasıl değiştirilir

1. **Yeni bir test dosyası ekleme.** Örneğin `tests/net/foo_test.cpp` oluşturun, `support/test.hpp` dosyasını include edin, testleri `TSUNAGI_TEST(name) { ... }` ile ve kontrolleri `TSUNAGI_CHECK` ile yazın. `main` yazmayın. Sonra `tests/CMakeLists.txt` dosyasına bir satır ekleyin: `tsunagi_add_test(foo_test net/foo_test.cpp)`.
2. **Yeni bir soket yardımcısı ekleme.** `support/net.hpp` içinde bildirin (`tsunagi::test` ad alanı, kısa bir yorumla), `support/net.cpp` içinde hatalar için `TSUNAGI_CHECK` kullanarak `tsunagi::test::name(...)` olarak tanımlayın ve özel yardımcıları `local_address` gibi anonim ad alanına koyun. CMake değişikliği gerekmez çünkü `net.cpp` zaten kütüphanededir.
3. **Yeni bir destek kaynak dosyası ekleme.** `support/x.hpp` ve `support/x.cpp` oluşturun, ardından `support/x.cpp` dosyasını `tests/CMakeLists.txt` içindeki `add_library(tsunagi_test_support STATIC ...)` listesine ekleyin.
4. **Bir testi, özelliği olmayan makinede atlatma.** Özelliği testin en başında kontrol edin ve `tsunagi::test::skip("reason")` çağırın. Bunu FD'ler açılmadan önce yapın, çünkü atlanan bir test FD kontrolünü atlar ama yine de sızdırabilir.
5. **Çekirdeği daha uzun bekleme.** `test.cpp` içinde `kFdRetries` / `kFdRetryUs` (FD kontrolü) ya da `loop.cpp` içinde `kRetries` / `kRetryUs` (loop açma) değerlerini değiştirin.
