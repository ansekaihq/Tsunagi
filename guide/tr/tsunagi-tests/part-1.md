# tsunagi-tests — bölüm 1: örnekler, test derlemesi, test desteği ve core/fs/file testleri

## Bu bölüm nedir

Tsunagi, Ansekai projesinin io_uring ağ motorudur. (Ansekai oyun backend platformudur. Tsunagi onun altındaki yalnızca motordur: döngüler (loop), soketler, zamanlayıcılar, dosyalar. HTTP, odalar, eklentiler ve oyun mantığı burada değil, Ansekai içinde durur.) io_uring, isteklerin bir halkaya (kernel ile paylaşılan bir kuyruk, ring) konduğu, kernel'in de sonuçları başka bir halkaya koyduğu Linux kernel arayüzüdür.

Bu bölümde üç grup dosya vardır:

1. `Tsunagi/examples` içinde dört küçük örnek program (bir HTTP hello sunucusu, çok thread'li bir HTTP sunucusu, bir UDP echo sunucusu, bir UDP sockperf yanıtlayıcısı). Genel API'nin nasıl kullanılacağını gösterirler.
2. Her testin nasıl kendi çalıştırılabilir dosyasına dönüştüğünü anlatan test derleme dosyası `Tsunagi/tests/CMakeLists.txt`.
3. Testlerin ilk yarısı: `core/buffer_test.cpp`, `core/loop_test.cpp`, `core/timer_test.cpp`, `core/write_pool_test.cpp`, `fs/fs_test.cpp` ve `net/file_test.cpp`.

`Tsunagi/tests/support` içindeki ortak yardımcı dosyalar (test makroları, soket yardımcıları, `open_loop`) bu parçanın içinde değildir, ama testler onları sürekli kullanır. Testleri okuyabilmeniz için "Baştan sona nasıl çalışır" bölümünde kısaca anlatılmışlardır. Kendi tam girdileri bu rehberin başka bir bölümündedir (belirsiz: hangi bölüm numarası; plan bunları bu modülün 2. parçasına koyuyor).

GoogleTest gibi bir test çatısı (framework) yoktur. Projenin küçük kendi çatısı vardır: test, `main`'den önce kaydedilen bir fonksiyondur, `main` onları tek tek çalıştırır ve başarısız bir kontrol `std::abort` çağırır.

## Baştan sona nasıl çalışır

Testler:

```
cmake (Tsunagi/CMakeLists.txt, only when tsunagi is the top project)
  add_subdirectory(tests)
    tsunagi_test_support  (static lib: test.cpp net.cpp loop.cpp big_buffer.cpp)
    tsunagi_add_test(name source) x 11  -> 11 executables, 11 ctest tests
ctest runs one executable at a time (RUN_SERIAL, TIMEOUT 120)
  executable main()  (support/test.cpp)
    for every registered TSUNAGI_TEST:
        before = open_fds()
        run the function          (SKIP if it throws Skipped)
        wait until open_fds() == before   (FD leak check)
        print "ok   <name>"
```

Her test dosyası `TSUNAGI_TEST(some_name) { ... }` yazar. Makro, statik bir fonksiyon ve statik bir `Registration` nesnesi tanımlar. Nesne `main` başlamadan önce oluşturulur ve adı ile fonksiyonu bir listeye ekler. Yani bir dosyadaki testlerin sırası, kaynak kodundaki sıradır (tek bir dosya içinde).

Çalıştırılabilir dosyaya bir argüman verilirse, yalnızca adı o argümanı içeren testler çalışır: `./loop_test posts`, `posts_keep_their_order` ve `post_*` testlerini çalıştırır.

Tipik bir ağ testi şöyle görünür:

```
Loop loop(options);                 // one io_uring ring on this thread
auto pair = socket_pair();          // two plain connected TCP fds: client, server
Stream stream(loop, pair.server);   // tsunagi wraps the server side
write_all(pair.client, "abc");      // plain blocking write from the test side
stream.on_recv([&](RecvResult c){ ... stream.close(); });
loop.run();                         // runs until nothing is pending
::close(pair.client);
```

Test tarafı bilerek düz bloklayan sistem çağrıları kullanır; böylece Tsunagi'deki bir hata, testteki bir hatanın arkasına saklanamaz.

Aşağıda kullanılan destek kelimeleri:
- `TSUNAGI_CHECK(x)`: `x` yanlışsa dosyayı, satırı ve metni yazdırır, sonra `abort` çağırır. Release derlemelerinde de çalışır (`assert`'ten farklı olarak).
- `TSUNAGI_TEST(name)`: bir test tanımlar ve kaydeder.
- `tsunagi::test::skip(reason)`: özel bir exception fırlatır; `main` `skip <name>: <reason>` yazdırır ve devam eder.
- `open_loop(options)`: bir `Loop` kurar; kernel ENOMEM derse (kilitli bellek, `ulimit -l`, doluysa) 10 ms arayla en fazla 300 kez dener. Hiç olmazsa testi atlar (skip).
- `socket_pair()`, `write_all()`, `read_all()`, `port_of()`, `random_bytes()`, `send_packet()`, `open_fds()`: düz soket yardımcıları.

Örnekler:

```
main() -> (some) worker threads, one Loop each, nothing shared
  worker: Loop -> Listener/UdpSocket -> callbacks -> loop.run()
```

Her worker kendi loop'unun, kendi soketinin ve kendi istemci tablosunun sahibidir; bu yüzden kilit gerekmez. `PortMode::Shared` (SO_REUSEPORT) ile her worker aynı porta bağlanır ve kernel bağlantıları ya da paketleri aralarında dağıtır.

## Dosyalar

### `Tsunagi/examples/hello_http/CMakeLists.txt` — hello_http örneğinin derlemesi

`main.cpp` dosyasından `hello_http` çalıştırılabilir dosyasını üretir, `tsunagi` kütüphanesini private olarak bağlar ve `-Wall -Wextra` açar. Bu örnekte tek thread olduğu için Threads bağlanmaz. Üstteki `Tsunagi/CMakeLists.txt` bunu `add_subdirectory(examples/hello_http)` ile ekler (yalnızca Tsunagi bir alt proje değilse).

### `Tsunagi/examples/hello_http/main.cpp` — en küçük HTTP sunucusu

8080 portunda tek thread'li bir sunucu. Boş satırla biten her istek aynı sabit "Hello, World!" cevabını alır. `Loop`, `Listener`, `Stream`, `on_accept`, `on_recv` ve `write` kullanımını gösterir.

#### Using bildirimleri
`tsunagi::net::tcp` içinden `AcceptResult`, `Listener`, `RecvResult`, `Stream`. Aşağıdaki kod için kısa adlar.

#### `kPort` (8080)
Dinlenecek TCP portu.

#### `kEntries` (256)
`LoopOptions::entries` değerine verilen io_uring halkasının boyutu (submission entry sayısı).

#### `kCpu` (0)
Loop thread'inin sabitlendiği (pin) CPU numarası (`LoopOptions::cpu`).

#### `kHeaderEnd` ("\r\n\r\n")
Bir HTTP isteğinin başlık kısmını bitiren baytlar. Sunucu bunlardan birini "bir istek tamamlandı" diye kabul eder. Gövdeleri (body) okumaz.

#### `kResponse`
Tam ve sabit HTTP/1.1 200 cevabı; `Content-Length: 13` ve `Connection: keep-alive` içerir, gövde `Hello, World!`. Bir literalin `string_view`'idir, yani tüm program boyunca yaşar. Bu yüzden onun sıfır kopyalı (zero copy) gönderimleri güvenlidir ve write pool'un kapatılmasının nedeni budur.

#### `struct Client`
Bir bağlantı ve o ana kadar gelen istek baytları.
- `stream`: `Stream` (kabul edilmiş bir TCP soketinin tsunagi sarmalayıcısı).
- `request`: `on_recv` parçalarından toplanan metin. Bir istek parçalar halinde gelebilir ve bir parça birden fazla istek içerebilir.

#### `main()`
Akış:
1. `tsunagi::Loop` kurulur: `entries = 256`, üç write pool sayısı da 0 (`write_small_count`, `write_medium_count`, `write_large_count`), `cpu = 0`. Sıfır sayı, o write pool boyut sınıfını kapatır. Yorum, cevapların sabit olduğunu, bu yüzden bir pool'un yalnızca bellek harcayacağını söyler.
2. `Listener::listen(loop, kPort)` dinleyen soketi açar.
3. `clients`, anahtarı dosya tanıtıcısı (file descriptor) numarası olan bir `unordered_map<int, Client>`'tir.
4. `listener.on_accept(...)`: her sonuç için çağrılır. Sonuçta hata varsa `cerr`'e yazdırılır ve dönülür. Yoksa `result->fd()` alınır, `Stream` `clients` içine taşınır (`emplace`) ve saklanan stream üzerinde `on_recv` ayarlanır.
5. `on_recv` içinde: sonuç bir hataysa ya da tampon boşsa (karşı taraf kapattı), `clients.erase(fd)` çağrılır; bu `Stream`'i yok eder ve böylece bağlantıyı kapatır. Aksi halde veri (`data->data()` tamponun bir string_view'idir) `client.request`'e eklenir, sonra bir döngüde: `kHeaderEnd` bulunduğu sürece, ona kadar (kendisi dahil) her şey silinir ve `client.stream.write(kResponse)` çağrılır.
6. URL'yi yazdırır ve `loop.run()` çağırır; bu yalnızca artık bekleyen hiçbir şey kalmayınca döner (pratikte hiç dönmez, çünkü listener her zaman bekler).

Sınır durumları ve tuzaklar:
- `on_recv` lambda'sı bir referans yakalamak yerine `fd`'yi yakalar ve istemciyi `clients.at(fd)` ile yeniden arar; çünkü `unordered_map` yeniden hash'leyebilir (rehash) ve silme, aynı stream'in callback'i içinde olur. Bir stream'i kendi callback'i içinde silmek burada serbesttir (kod buna dayanır).
- `\r\n\r\n` içermeyen ikili (binary) ya da çok büyük istekler `request`'i sınırsız büyütür. Bu bir örnektir, sağlamlaştırılmış bir sunucu değildir.
- Düz (multishot olmayan) bir receive kullanır; varsayılan `RecvMode`.

### `Tsunagi/examples/multithread_http/CMakeLists.txt` — multithread_http örneğinin derlemesi

hello_http ile aynı, ama önce `find_package(Threads REQUIRED)` yapar ve `std::jthread` başlattığı için `Threads::Threads` de bağlar.

### `Tsunagi/examples/multithread_http/main.cpp` — thread başına bir loop'lu HTTP sunucusu

hello_http ile aynı HTTP fikri, ama 16 worker thread; her birinin kendi loop'u, aynı portta kendi listener'ı ve kendi cevap metni ("Hello from worker N") vardır. `PortMode::Shared`, `HugePageMode::Hugetlb` ve `RecvMode::Multishot` kullanımını gösterir.

#### Using bildirimleri
hello_http'tekiyle aynı dört tane.

#### `kPort` (8080), `kEntries` (256), `kHeaderEnd`
Aynı anlamlar. `kEntries` üzerindeki yorum, halkaların kilitli bellek olduğunu ve varsayılan boyutun çok thread'le yetmediğini söyler.

#### `struct Client`
hello_http'tekiyle aynı: `stream` ve `request`.

#### `make_response(unsigned id)`
`id` numaralı worker için HTTP cevap string'ini `std::format` ile üretir: gövde `"Hello from worker {id}\n"`, doğru `Content-Length` gövde boyutundan hesaplanır. `std::string` döner. `worker` içinde her worker için bir kez çağrılır. Saf (pure) fonksiyon, yan etkisi yok.

#### `worker(unsigned id)`
Bir worker thread'inin tüm yaşamı.
1. `Loop`: `entries = 256`, üç write pool sayısı 0, `cpu = id` (yani N numaralı worker N numaralı CPU'ya oturur) ve `huge_page_mode = HugePageMode::Hugetlb` (receive tampon halkası büyük sayfalar (huge pages) kullanır ve huge page havuzu bunu karşılayamazsa loop kurulumu exception fırlatır).
2. `Listener::listen(loop, kPort, {.port_mode = PortMode::Shared})`. Shared, SO_REUSEPORT demektir: tüm worker'lar aynı porta bağlanır, kernel yeni bağlantıları dağıtır.
3. Cevabı bir kez üretir, `clients`'i oluşturur.
4. `on_accept` hello_http gibidir. `on_recv` lambda'sı `&clients`, `&response`, `fd` yakalar. Worker'a ait paylaşılan `response` string'ini yazar. Bir yorum, bu kadar küçük bir cevapta zero copy'nin kazandırdığından fazlasına mal olduğunu söyler.
5. `on_recv`, `tsunagi::RecvMode::Multishot` ile kaydedilir: kernel'deki tek bir receive isteği, her okuma için ayrı istek yerine veri vermeye devam eder.
6. `loop.run()`.

Not: yazma işlemi worker'ın sahibi olduğu bir `std::string` olan `response`'tan yapıldığı için, string gönderimler boyunca yaşamalıdır; yaşar, çünkü `worker`'ın sonuna kadar durur.

#### `main()`
`count = 16` yapar (asıl fikir `std::max(std::thread::hardware_concurrency(), 1u)` yorum olarak bırakılmıştır, `<algorithm>` include'u bunun içindir). `count` tane `std::jthread` başlatır. Her thread `worker(id)`'yi bir try bloğu içinde çalıştırır; blok `std::system_error`'ı yakalar (örneğin halka oluşturulamadı çünkü kilitli bellek sınırı doldu ya da huge page yok) ve `worker N failed` yazdırır. Kaç worker'ın dinlediğini yazdırır. Sonra `main` biter ve `jthread` yıkıcıları join yapar, böylece worker'lar çalıştıkça süreç ayakta kalır.

Tuzak: `cpu = id` ile CPU sabitlemede, 16'dan az CPU'lu bir makinede yüksek numaralı worker'lar başarısız olur (tam olarak ne olacağına `Loop` karar verir; bu dosyadan belirsiz).

### `Tsunagi/examples/udp_echo/CMakeLists.txt` — udp_echo örneğinin derlemesi

Aynı kalıp: Threads, tek çalıştırılabilir dosya `udp_echo`, `tsunagi` ve `Threads::Threads` bağlanır, `-Wall -Wextra`.

### `Tsunagi/examples/udp_echo/main.cpp` — UDP echo sunucusu

Her paketi, 9000 portunda ve birkaç worker thread ile, göndericisine geri yollar.

#### Using bildirimleri
`tsunagi::net::udp` içinden `RecvResult` ve `UdpSocket`.

#### Sabitler
- `kPort` = 9000.
- `kMaxWorkers` = 16: thread sayısının üst sınırı.
- `kEntries` = 1024: halka boyutu.
- `kBufferCount` = 1024: loop'un tampon halkasında kaç receive tamponu olduğu.
- `kBufferSize` = 2048: her birinin boyutu. Yorum, normal bir paket için yeterli olduğunu, daha büyük paketin truncated (kesildi) bayrağı ayarlı geldiğini söyler.

#### `worker(unsigned id)`
1. Bu boyutlarla, write pool sayıları 0 ve `cpu = id` olan bir `Loop` kurar.
2. `UdpSocket::bind(loop, kPort, {.port_mode = PortMode::Shared})`. Tüm worker'lar aynı porta bağlanır; yorum, kernel'in worker'ı göndericinin adresine göre seçtiğini söyler (yani bir gönderici hep aynı worker'a düşer).
3. `socket.on_recv(...)`: hata varsa yazdırır ve döner. Aksi halde `socket.send_to(std::move(packet->data), packet->from)`. `packet->data` bir receive `Buffer`'ıdır ve `packet->from` gönderici adresidir. Tamponu `send_to`'ya taşımak kopya yapılmaması demektir: soket, paket gönderilene kadar tamponu hayatta tutar.
4. `loop.run()`.

#### `main()`
`count = std::clamp(hardware_concurrency() / 2, 1u, kMaxWorkers)`, `worker` çalıştıran `count` tane jthread başlatır, her thread için `std::system_error` yakalar, sayıyı ve `udp://localhost:9000` yazdırır.

### `Tsunagi/examples/udp_sockperf/CMakeLists.txt` — udp_sockperf örneğinin derlemesi

Aynı kalıp, çalıştırılabilir dosya `udp_sockperf`.

### `Tsunagi/examples/udp_sockperf/main.cpp` — sockperf'e cevap verir ve saniyedeki paket sayısını yazdırır

sockperf bir ağ gecikmesi (latency) aracıdır. Bu program onun "ping-pong" paketlerini cevaplar ve saniyede kaç paket geldiğini yazdırır. Port 9001.

#### Sabitler
- `kPort` = 9001, `kMaxWorkers` = 16, `kEntries` = 1024, `kBufferCount` = 1024.
- `kBufferSize` = 512: sockperf paketleri küçüktür ve küçük bir halka CPU önbelleğinde (cache) kalır (yorum).
- `kHeaderSize` = 14: bundan kısa bir sockperf paketi yok sayılır.
- `kFlagsOffset` = 9: paket içinde bayrak baytının bayt indeksi.
- `kClientFlag` = 0x01: istemci, bu bayrak hâlâ ayarlı olan paketleri yok sayar; sunucu cevapta bunu temizler.
- `kPongFlag` = 0x02: istemci bu paketin cevabını bekler; sunucu yalnızca bu bayrağa sahip paketlere cevap verir.

(sockperf başlığının yerleşimi yalnızca bu sabitlerden gelir; belirsiz: tam başlık biçimi.)

#### `g_packets`
`std::atomic<uint64_t>`, son rapordan beri tüm worker'ların paketleri. Worker'lar yerel sayaçlarını her 100 ms'de buna ekler. Worker 0 her saniye onu okur ve sıfırlar (`exchange(0)`). Tüm erişimler `memory_order_relaxed` kullanır.

#### `worker(unsigned id)`
1. `udp_echo` ile aynı `Loop` ve paylaşımlı portlu `UdpSocket`, `kBufferSize` 512 ile.
2. Yerel sayaç `packets`, worker başına bir tane. Yorum, paylaşılan bir sayacın her paketi yavaşlatacağını söyler.
3. `on_recv`: hatada yazdırır; yoksa `packets++`; paket `kHeaderSize`'dan kısaysa döner; `char &flags = packet->data.mutable_data()[kFlagsOffset]` alınır; `kPongFlag` ayarlı değilse döner (cevap yok); aksi halde `flags &= ~kClientFlag` (baytı yerinde değiştirir) ve `send_to(std::move(packet->data), packet->from)`. Yani aynı bellek geri gönderilir, kopya yoktur.
4. `every(100ms, ...)` kullanan bir `Timer publish(loop)`, yerel `packets`'i `g_packets`'e ekler (relaxed) ve sıfırlar.
5. Bir `Timer report(loop)`; yalnızca `id == 0` ise `report.every(1s, ...)`, `g_packets.exchange(0) packets/s` yazdırır. Diğer worker'larda `report` zamanlayıcı nesnesi vardır ama hiç kurulmaz (armed olmaz).
6. `loop.run()`.

Her iki zamanlayıcı da `worker`'ın yerel değişkenleridir ve `run()` dönene kadar yaşar; bu gereklidir: bir zamanlayıcıyı yok etmek onu iptal eder.

#### `main()`
`udp_echo` ile aynı: clamp, jthread'ler, try/catch, `udp://localhost:9001` ile mesaj.

Sınır durumu: sayı yalnızca alınan paketlerdir; cevaplanmayanlar da dahildir.

### `Tsunagi/tests/CMakeLists.txt` — testler nasıl derlenir

#### Kütüphane `tsunagi_test_support`
`support/test.cpp`, `support/net.cpp`, `support/loop.cpp`, `support/big_buffer.cpp` dosyalarından statik bir kütüphane. Include dizini `tests/` klasörünün kendisidir (`PUBLIC .`); testlerin `#include "support/test.hpp"` yazmasının nedeni budur. `tsunagi` ve `Threads::Threads` kütüphanelerini public olarak bağlar, böylece her test ikisini de alır.

#### Fonksiyon `tsunagi_add_test(name source)`
"Her dosya bir çalıştırılabilir dosya ve bir testtir" (yorum). Şunları yapar:
1. `add_executable(name source)`.
2. `tsunagi_test_support`'u private olarak bağlar ve `-Wall -Wextra` ekler.
3. ctest için `add_test(NAME name COMMAND name)`.
4. `TIMEOUT 120` saniye ve `RUN_SERIAL TRUE` ayarlar. Yorum nedenini açıklar: halkalar ve zero copy gönderimler kullanıcının `ulimit -l` (kilitli bellek sınırı) değerini paylaşır ve birlikte çalışan testler bunu birbirinden alır.

#### 11 kayıt
`loop_test`, `buffer_test`, `timer_test`, `write_pool_test` (core klasörü), `socket_test`, `listener_test`, `stream_test`, `file_test`, `udp_test`, `modes_test` (net klasörü), `fs_test` (fs klasörü). Yeni bir dosya eklemek bir satır daha eklemektir.

### `Tsunagi/tests/core/buffer_test.cpp` — receive tamponları ve huge page'ler

`tsunagi::Buffer`'ı (ölünce yuvasını loop'un tampon halkasına geri veren alınmış bir parça), `BufferMode`'u ve `HugePageMode`'u test eder. Her test `support/test.cpp` içindeki `main` ile çalıştırılır.

#### `mapping_field(address, field)` (anonim namespace)
`/proc/self/smaps` dosyasını okur ve `address`'i içeren bellek eşlemesinin (mapping) adı verilen alanının, örneğin `KernelPageSize`, sayısını (kB cinsinden) döner. Ayrıştırıcı (parser) satır satır okur; `start-end ` biçimindeki bir satır yeni bir eşleme başlatır ve adres içindeyse `inside` ayarlar; `inside` iken `field:` ile başlayan bir satır sayısını döner. Bulunamazsa -1 döner. Yalnızca `page_size_of` tarafından kullanılır.

#### `page_size_of(HugePageMode mode)` (anonim namespace)
Verilen huge page moduyla küçük bir loop kurar (64 entry, 2048 baytlık 16 tampon), bir soket çifti yapar, istemciden bir bayt `x` yazar, istemciyi kapatır, sonra bir `Stream` üzerinde alır. İlk boş olmayan `on_recv` içinde, alınan verinin belleği için `mapping_field`'dan `KernelPageSize` ister. Yani receive tampon belleğinin sayfa boyutunu söyler. kB döner (4 = normal sayfa, 2048 = 2 MB huge page) ya da -1. `Loop` yapıcısından `std::system_error` fırlatabilir (hugetlb testinin yakaladığı budur).

#### Test `empty_buffer_has_no_data`
Varsayılan bir `Buffer` `empty()`'dir, `size() == 0`'dır, `data()` boştur. Varsayılan durumu kontrol eder.

#### Test `buffer_goes_back_once`
"abc" alınır ve alınan `Buffer` callback'ten `kept` içine taşınır; stream kapatılır. `run`'dan sonra `kept.data() == "abc"` ve halkada 4 tamponun 3'ü kullanılabilirdir (`loop.buffers().available()`), yani tutulan bir tampon yuvasını tutar. `kept`'ten `moved` move-construct edilir: `kept` boş olur ve available 3 kalır (taşıma geri vermez). `moved`'a `Buffer()` atamak yuvayı geri verir: available 4. Yani yuva tam olarak bir kez geri gider.

#### Test `mutable_data_changes_the_bytes`
`on_recv` içinde `chunk->mutable_data()[1] = 'X'` ve sonra `data() == "aXc"`. `mutable_data` yerinde değişikliğe izin verir (udp_sockperf örneği bunu kullanır).

#### Test `incremental_buffers_share_memory`
`BufferMode::Incremental` ile loop (veri geldikçe büyük bir kernel tamponu birçok küçük parçaya kesilir, böylece birkaç `Buffer` aynı bellek bloğunu paylaşabilir). Bir yazıcı thread 64 KB rastgele veriyi 37 baytlık parçalar halinde gönderir. Alıcı parçaları `held` içinde tutar; 3 tane tutulunca bunları `result`'a ekler ve `held`'i temizler. Akışın sonunda (boş parça) kapatır. `run` ve `join`'dan sonra hâlâ tutulanları ekler. `result == data` olduğunu ve 4 tamponun hepsinin yeniden kullanılabilir olduğunu kontrol eder. Şunu kanıtlar: paylaşılan bir tamponun küçük parçalarını tutmak çalışır, sıra korunur ve tüm parçalar ölünce bellek geri verilir.

#### Test `off_mode_uses_normal_pages`
`page_size_of(HugePageMode::Off) == 4`.

#### Test `hugetlb_mode_uses_huge_pages`
`page_size_of(Hugetlb) == 2048`. Loop exception fırlatırsa kod ENOMEM (boş havuz) ya da EINVAL (hugetlbfs olmayan kernel) olmalıdır, yoksa test başarısız olur; sonra uygun bir nedenle `skip` çağırır. Yani bu test huge page olmayan makinelerde atlanır.

#### Test `auto_mode_never_fails_for_an_empty_pool`
`HugePageMode::Auto` 4 ya da 2048 sayfa boyutu verir ve hiç exception fırlatmaz.

#### Test `hugetlb_mode_fails_above_the_pool`
`Hugetlb` ile 64 KB'lık 32768 tampon ister (yorum: 1024 huge page, 2 GB). Loop kurulursa test atlanır (havuz istekten büyüktür). Exception fırlatırsa kod ENOMEM ya da EINVAL olmalıdır. Sonra aynı boyutlarla `Auto` çalışmalı ve `loop.buffers().huge_pages()` false olmalıdır (normal sayfalara geri düştü).

#### Test `bad_buffer_count_throws`
`buffer_count = 3` (2'nin kuvveti değil) `Loop` yapıcısından `std::system_error` fırlatmalıdır. (Arkasındaki kural Loop kodundadır; bu test yalnızca 3'ün reddedildiğini gösterir.)

### `Tsunagi/tests/core/loop_test.cpp` — olay döngüsü (event loop)

`tsunagi::Loop`'u test eder: `run`, `wait`, `stop`, `next_tick`, `post`, `get_sqe`, `cancel`, tamamlanma dağıtımı (completion dispatch), exception'lar, thread kuralları, CPU sabitleme, SQPOLL.

Bir `Completion` (`tsunagi::detail::Completion`), sanal `complete(int res, uint32_t flags)` fonksiyonu olan temel sınıftır; loop biten her io_uring isteği (CQE, completion queue entry) için onu çağırır. `get_sqe(&completion)` bir gönderim yuvası (SQE) verir ve completion'ı ona bağlar.

#### `class TestCompletion` (anonim namespace)
Testler için bir `Completion`. `complete`, `calls`'ı artırır ve `function` ayarlıysa onu `res` ve `flags` ile çağırır. Aşağıda her yerde kullanılır.

#### `struct Pipe` (anonim namespace)
`::pipe`'ın RAII sarmalayıcısı. Yapıcı çalıştığını kontrol eder, yıkıcı iki ucu da kapatır. Kimsenin yazmadığı `fds[0]` üzerindeki bir okuma, birçok testte bir isteği sonsuza kadar bekletmek için kullanılan hiledir; böylece loop uyur.

#### `small_loop(entries = 64)` (anonim namespace)
`entries`, `buffer_count = 16`, `buffer_size = 2048` ile `LoopOptions` döner.

#### Test `empty_run_returns`
Bekleyen hiçbir şey olmayan bir loop: `run()` ve `wait()` hemen döner.

#### Test `ticks_run_in_order`
`next_tick`, bir fonksiyonu sonraki loop turuna sıraya koyar. Bir tick'in içinden sıraya konan tick, önceden sıraya konanlardan sonra çalışır. Beklenen sıra 1, 2, 3.

#### Test `completion_is_dispatched`
Bir NOP (hiçbir şey yapmaz) isteği; `run()` `complete`'i bir kez çağırır.

#### Test `full_queue_is_submitted`
8 entry'lik halka; `run`'dan önce 5000 NOP istenir. `get_sqe` kendisi göndermeli (submit) ve yer açmalıdır. 5000'inin hepsi tamamlanır.

#### Test `completion_can_rearm`
`calls` 1000'e ulaşana kadar kendi callback'inde yeni bir NOP isteyen bir completion. Callback içinde yeniden kurma (re-arm) çalışır.

#### Test `multishot_counts_pending_until_cancel`
Bir pipe üzerinde multishot poll (tek istek, çok olay). Her olayda `IORING_CQE_F_MORE` ayarlıdır. Callback baytı okur ve 3 olaya kadar bir sonrakini yazar, sonra `loop.cancel(&poll)`. Beklenen: 3 olay, toplam 4 çağrı (sonuncusu iptalden sonraki, MORE'suz son completion'dır). Loop'un bir multishot isteği son CQE'sine kadar bekleyen saydığını gösterir; böylece `run` erken dönmez ve takılmaz da.

#### Test `stop_in_completion_leaves_pending`
Boş bir pipe üzerindeki okuma bekleyen kalır; bir NOP `loop.stop()` çağırır. `run`'dan sonra: NOP bir kez çağrıldı, okuma 0 kez. `stop`, bekleyen istekler olsa bile `run`'ı bitirir.

#### Test `stop_in_tick_does_not_block`
Aynısı, ama `stop` bir `next_tick`'ten çağrılır. `run` dönmeli ve pipe'ı bekleyerek bloklanmamalıdır.

#### Test `exception_does_not_dispatch_twice`
İki NOP; ilk completion `std::runtime_error` fırlatır. İlk `run` onu yeniden fırlatır. İkinci `run` yine de ikinci completion'ı tam bir kez, ilkini de tam bir kez çağırmalıdır. Yani exception fırlatan bir callback, loop'un aynı CQE'yi yeniden dağıtmasına yol açmaz.

#### Test `exception_in_tick_keeps_the_rest`
Bir tick exception fırlatır, sonraki tick ikinci `run`'da yine de çalışmalıdır (count == 1).

#### Test `ticks_do_not_starve_io`
Kendini sonsuza kadar yeniden sıraya koyan bir tick (`spin`) ve bir pipe üzerinde okuma; başka bir thread 50 ms sonra bir bayt yazar; okuma callback'i loop'u durdurur. Okuma tamamlanmalıdır: meşgul tick'ler G/Ç'yi (I/O) engelleyemez.

#### Test `blocked_loop_wakes_for_io`
Kernel'de uyuyan bir loop (yalnızca bekleyen bir okuma), başka bir thread 50 ms sonra pipe'a yazınca uyanır. Okunan baytın `x` olduğunu kontrol eder.

#### Test `other_thread_is_rejected`
Bir loop, onu kullanan thread'e bağlıdır. Başka bir thread `get_sqe` ve sonra `loop.wait()` çağırır; `wait` `std::system_error` fırlatmalıdır. (Not: diğer thread'den `get_sqe`'nin kendisi testte `wait`'ten önce çağrılır; yalnızca `wait`'in fırlatması kontrol edilir.)

#### Test `cpu_option_pins_the_thread`
Yeni bir thread'de `.cpu = 0` ile `Loop`; sonrasında thread'in CPU affinity'sinde tam olarak bir CPU vardır ve o CPU 0'dır. Yani yapıcı çağıran thread'i sabitler.

#### Test `post_runs_on_the_loop_thread`
`post`, bir fonksiyonu loop'a vermenin thread-safe yoludur. Bir okuma loop'u uykuda tutar; başka bir thread 30 ms sonra bir fonksiyon post eder; fonksiyon thread kimliğini kaydeder ve `stop` çağırır. Beklenen: `run`'ı çağıran thread üzerinde çalıştı.

#### Test `posts_keep_their_order`
Başka bir thread 10000 fonksiyon post eder; her biri kendi indeksini ekler; sonuncusu loop'u durdurur. 10000'inin hepsinin aynı sırada çalıştığını kontrol eder.

#### Test `a_loop_can_go_once_its_post_ran`
2000 kez tekrarlanır. Başka bir thread iki fonksiyon post eder; ikincisi loop'u durdurur. `run`'dan sonra ana thread loop'u yok eder (`loop.reset()`), diğer thread ise ikinci `post`'u hâlâ bitiriyor olabilir. Yorum şunu açıklar: post edilmiş bir fonksiyonu bekleyen, fonksiyon çalışır çalışmaz loop'u yok edebilir, bu yüzden `post` bundan sonra loop'a dokunmamalıdır; ilk post loop'u uyandırır ve loop, uyandırma yazılmadan önce ikinci fonksiyonu alabilir. Bu bir yarış (race) testidir; başarısızlık bir çökme ya da sanitizer raporu olarak görünür.

#### Test `post_can_come_before_run`
Aynı thread'de `run`'dan önce `post`: bir kez çalışır ve loop'u durdurur.

#### Test `post_does_not_keep_run_alive`
Bekleyen hiçbir şey yokken, `post` var olsa da `run` ve `wait` döner (post mekanizması bekleyen iş olarak sayılmamalıdır). (Test gövdesinde kendi başına bir post çağrısı yoktur; yalnızca boşta bir loop'un döndüğünü kontrol eder, `empty_run_returns` ile aynı.)

#### Test `post_works_with_sqpoll`
`post_runs_on_the_loop_thread` ile aynı fikir, ama `SubmitMode::Sqpoll` ile (bir kernel thread'i gönderim halkasını yoklar (poll), böylece `io_uring_enter` her zaman gerekmez). Başka bir thread'den post et, count 1 bekle.

### `Tsunagi/tests/core/timer_test.cpp` — zamanlayıcılar

`tsunagi::Timer`'ı test eder: `after`, `every`, `stop`, `active`, `TimerMode` (atla ya da yakala (catch-up)), taşıma ve callback içinde yok etme.

#### `kSmallLoop` ve `milliseconds_since(start)` (anonim namespace)
`kSmallLoop` her zamanki 64 entry, 2048'lik 16 tampondur. `milliseconds_since`, bir `steady_clock` zamanından beri geçen milisaniyeyi `double` olarak döner. `Clock`, `std::chrono::steady_clock` için bir takma addır (alias).

#### Test `after_runs_once_on_time`
`after(30ms, ...)` bir kez çalışır, 30 ms'den önce değil, ve `active()` kurulduktan sonra true, çalıştıktan sonra false olur.

#### Test `every_keeps_its_period`
`every(10ms)`, 20 çalışmadan sonra dur. Süre 200 ile 260 ms arasında. Yorum: zamanlar mutlaktır, bu yüzden çalışmaların küçük gecikmeleri birikmez (kayma yok, drift free).

#### Test `skip_mode_drops_missed_runs`
Varsayılan mod. İlk çalışma 55 ms uyur (loop'u bloklar), 3. çalışma zamanlayıcıyı durdurur. Çalışma sayısı 3 olmalı ve toplam süre en az 70 ms olmalı. Yorum, bir sonraki çalışmanın zaten kurulduğunu ve geç geldiğini; üçüncünün ondan tam bir periyot sonra olduğunu söyler. Yani varsayılan (skip) modda kaçırılan çalışmalar tekrarlanmaz, atılır.

#### Test `catch_up_mode_runs_missed_ones`
`TimerMode::CatchUp` ile aynısı: ilk çalışma 55 ms uyur; 6. çalışmada dur. Toplam süre 95 ms'nin altında olmalı, yani kaçırılan çalışmalar beklemeden arka arkaya geldi.

#### Test `runs_never_overlap`
Periyot 1 ms, her çalışma 3 ms uyur ve bir `inside` bayrağı ayarlar; başında `TSUNAGI_CHECK(!inside)`. 5 çalışma. Callback'ler hiçbir zaman iç içe çalışmaz.

#### Test `stop_keeps_it_from_running`
`after(10ms, fail)`, sonra iki kez `stop()` (iki kez durdurmaya izin vardır), `active()` false, `run()` callback çalışmadan döner.

#### Test `destroyed_timer_does_not_run`
`every(1ms)` ile kurulmuş bir zamanlayıcı iç bir kapsamda yok edilir; `run` onu çağırmamalıdır.

#### Test `loop_can_die_with_a_stopped_timer`
Durdurulmuş bir zamanlayıcı ve sonra loop ölür (zamanlayıcı loop'tan sonra tanımlanmıştır, bu yüzden önce o ölür; kontrol edilen, kapsamın sonunun güvenli olmasıdır).

#### Test `calling_again_replaces_the_timer`
`after(5ms, fail)` sonra `after(10ms, count)`: ikinci çağrı ilkinin yerini alır. Çalışma sayısı == 1.

#### Test `after_can_arm_itself_from_its_callback`
5 çalışmaya kadar `after(1ms, callback)` ile kendini yeniden kuran bir `std::function` callback'i.

#### Test `timer_can_die_in_its_callback`
Tek seferlik bir zamanlayıcı ve tekrarlayan bir zamanlayıcı `unique_ptr` ile tutulur; kendi callback'leri onları `reset()` eder. Güvenli, ikisi de null olur.

#### Test `timer_can_move_while_active`
Kuruluyken `Timer moved = std::move(timer)`: `moved.active()` true, eskisi false ve callback yine de bir kez çalışır.

#### Test `many_timers_run_in_time_order`
Ters sırada oluşturulan 5 zamanlayıcı (önce indeks 4, gecikme `(index+1) * 5ms`). Çalışma sırası 0, 1, 2, 3, 4 olmalı. Vector `reserve` edilmiştir, böylece `Timer` nesneleri kuruluyken yer değiştirmez.

#### Test `timer_works_with_sqpoll`
`SubmitMode::Sqpoll` ile `every(2ms)` zamanlayıcısı, 5 çalışma.

### `Tsunagi/tests/core/write_pool_test.cpp` — yazma tampon havuzu (write buffer pool)

Write pool, üç boyut sınıfında önceden hazırlanmış gönderim tamponları kümesidir: küçük (`kWriteSmallSize`, 4 KB), orta (`kWriteMediumSize`, 64 KB) ve büyük (`kWriteLargeSize`, 1 MB). `loop.allocate(size)`, bir `WriteBuffer` döner (`append`, `resize`, `view`, `data`, `size`, `capacity`, `clear`, `pooled` olan, optional ile sarılmış bir tutamaç). Doğru sınıf doluysa daha büyük bir sınıfı dener, sonra heap'i ("overflow"), `write_overflow_limit` bayta kadar. `loop.write_stats()` `pool_allocations`, `overflow_allocations`, `overflow_bytes`, `failed_allocations` değerlerini gösterir.

#### `kTinyPool` ve `kRegisteredPool` (anonim namespace)
- `kTinyPool`: 2 küçük yuva, 1 orta, 1 büyük, `write_overflow_limit = 8192`. Toplam dört yuva; heap en fazla 8 KB alır.
- `kRegisteredPool`: 8 küçük, 2 orta, 0 büyük, `registered_buffers = true` (havuz belleği kernel'e kaydedilir (registered), `WriteMode::ZctxFixed` buna ihtiyaç duyar).

#### Test `buffer_builds_data_like_a_string`
`allocate(100)`, kapasitesi 4 KB olan (küçük sınıf) havuzlu bir tampon döner. İki kez `append` `"hello world"` verir; `data()[0] = 'H'`; `resize(5)` `"Hello"` verir; `clear()` boyutu 0 yapar.

#### Test `append_refuses_what_does_not_fit`
Kapasiteden fazlasını eklemek ya da yeniden boyutlandırmak false döner ve hiçbir şeyi değiştirmez (boyut 0 kalır).

#### Test `size_picks_the_class`
4 KB, 4 KB + 1, 64 KB + 1 boyutları sırasıyla küçük, orta, büyük kapasite verir.

#### Test `full_class_moves_to_a_bigger_one`
2 küçük yuva alındıktan sonra, üçüncü bir `allocate(10)` hâlâ havuzludur ama orta kapasiteyle.

#### Test `released_slot_is_used_again`
4 yuvanın hepsini al (`pool_allocations == 4`), bırak, yeniden ayır: havuzlu ve sıfır overflow ayırma.

#### Test `full_pool_overflows_to_the_heap`
4 yuva da tutulurken, `allocate(5000)` kapasitesi tam 5000 olan havuzsuz bir tampon döner (hepsi alınmış olduğu için bir yuva kullanamadı). `overflow_allocations == 1`, `overflow_bytes == 5000`; sıfırlamadan sonra `overflow_bytes == 0`.

#### Test `data_bigger_than_a_slot_uses_the_heap`
Sınıf başına bir yuvalı bir havuz ve 2 MB'lık bir istek (büyük sınıftan büyük): heap, havuzlu değil.

#### Test `overflow_limit_is_a_hard_limit`
Havuz dolu, limit 8192. İlk 6000 çalışır; ikinci 6000 boş bir optional döner ve `failed_allocations == 1`. İlki bırakıldıktan sonra 6000 yeniden çalışır.

#### Test `pool_can_be_turned_off`
Tüm sayılar 0, limit 1024: `allocate(100)` bir heap tamponudur; `allocate(2000)` başarısız olur (limitin üstünde).

#### Test `moved_buffer_is_released_once`
Bir `WriteBuffer`'ı taşımak eskisini boyut 0 ile bırakır, yenisi veriyi tutar; eskisini yok etmek yuvayı serbest bırakmaz (hâlâ `"abc"`). Yeni bir tampon atayıp sonra `WriteBuffer()` atamak yuvaları serbest bırakır; sonraki dört ayırmada yine overflow yoktur. Taşımada çift serbest bırakmaya (double release) ya da sızıntıya karşı koruma sağlar.

#### Test `pool_data_reaches_the_peer_in_every_mode`
Her `WriteMode` için (Normal, Zctx, ZctxFixed, Coalesced): bir loop aç (`open_loop` ile, atlayabilir), bir soket çifti ve bir `Stream` yap, 4096 rastgele baytlık 8 tampon ayır (seed = indeks), `stream.write(std::move(buffer), {}, mode)`, tamponları bırak. Bir okuyucu thread her şeyi `read_all` ile okur. `run`'dan sonra: veri eşit, `stream.pending_bytes() == 0` ve yeni bir ayırma havuzludur (yuvalar geri geldi). Yorum, blok bittikten sonra her tamponun belleğinin gitmiş olduğunu; stream'in onu tutması gerektiğini söyler. (Zctx = sıfır kopyalı gönderim (zero copy send); ZctxFixed = kayıtlı bellekten sıfır kopya; Coalesced = küçük yazmaların birleştirilmesi; tam anlamı Stream kodundadır, bu dosyadan belirsiz.)

#### Test `slot_returns_after_the_write`
Yalnızca bir küçük yuva. `Zctx` ile yaz, tutamacı bırak. Kernel hâlâ onu tutar, bu yüzden yeni bir `allocate(10)` havuzlu değildir. `run`'dan sonra yeniden havuzludur. Sıfır kopyalı bir gönderim, kernel'in ikinci bildirimine kadar yuvayı tutar.

#### Test `heap_buffer_can_be_sent`
Havuz kapalı, `registered_buffers = true`; 1 MB'lık bir heap tamponu `ZctxFixed` ile gönderilir. Yorum, heap belleğinin kayıtlı olmadığını, bu yüzden modun normal zero copy'ye geri düştüğünü söyler. Veri eşit ve sonrasında `overflow_bytes == 0`.

#### Test `closed_stream_frees_its_buffers`
`kTinyPool`. Bir stream'e dört tampon yazılır, sonra stream `run`'dan önce aynı kapsamda yok edilir. Callback'ler bir hata almalı (cancelled > 0) ve sonrasında dört havuz yuvasının hepsi boştur.

#### Test `udp_sends_pool_data`
Normal, Zctx, ZctxFixed için: port 0'a (boş herhangi bir port) bağlı bir `UdpSocket` sunucusu ve istemcisi. İstemci, havuzdan bir tamponu "from the pool" metniyle `127.0.0.1` ve sunucunun portuna `send_to` eder; sunucu alır ve iki soketi de kapatır. Metni kontrol eder. (Coalesced UDP için test edilmez.)

### `Tsunagi/tests/fs/fs_test.cpp` — asenkron dosyalar

`tsunagi::fs`'i test eder: `File::open`, `File::read`, `File::write`, `File::sync`, `File::pending`, `File::fd`, serbest fonksiyonlar `make_directory`, `rename`, `status`, `remove`. Sonuçlar `std::expected` tarzındadır (`has_value()`, `->`, `*`, `.error()`): `OpenResult`, `IoResult` (bayt sayısı), `DoneResult`, `StatusResult` (`size`, `directory` içerir).

#### `kSmallLoop`, `class TempFolder`, `pattern`, `open_now` (anonim namespace)
- `TempFolder`: `mkdtemp("/tmp/tsunagi_fs_XXXXXX")` ile bir dizin yapar, yıkıcıda `remove_all` ile siler. `operator/(name)` `path + "/" + name` döner.
- `pattern(size, seed)`: belirlenimci (deterministic) baytlar: `seed + index*31 % 251`. Diskte ne olması gerektiğini bilmek için kullanılır.
- `open_now(loop, path, options)`: `File::open` başlatır, loop'u bitene kadar çalıştırır, çalıştığını kontrol eder ve `File`'ı döner.

#### Test `write_then_read_back`
3 MB yazar, sonra `sync`, sonra geri okur; hepsi callback'lerin içinde zincirlenmiştir. Her şey eşit; sonunda `file.pending() == 0`.

#### Test `read_stops_at_the_end`
"hello" yazıldıktan sonra: offset 2'den okumak 3 bayt "llo" verir; offset 50'den okumak 0 verir (dosya sonu bir hata değildir).

#### Test `a_call_can_move_more_than_four_gigabytes`
`/dev/null`'a 4,06 GiB'lık tek bir yazma ve son 4 baytında bir işaret olan, geri kalanı delik bir dosyadan aynı uzunlukta tek bir okuma. İkisi de uzunluğun tamamını vermeli ve işaret tamponun sonuna düşmelidir. `BigBuffer` bunu 64 MB bellekle mümkün kılar.

#### Test `many_writes_at_once_land_at_their_offsets`
Her biri kendi offset'inde, ters sırada verilen 64 KB'lık 32 yazma. 64 entry'lik halkanın aynı anda alabileceğinden fazla mı? Yorum, loop'un kendisinin gönderip yer açtığını söyler. Hepsi bitince, geri okunan dosya her parçayla eşleşir.

#### Test `a_pool_buffer_lives_until_the_write_ends`
`File::write`, `loop.allocate(4096)`'dan taşınmış bir `WriteBuffer` kabul eder; dosya, yazma bitene kadar onu tutar; sonuç 4096 ve içerik eşleşir.

#### Test `errors_come_back_as_codes`
Var olmayan bir dosyanın açılması `no_such_file_or_directory` verir. Var olan bir dosyanın `exclusive` ile açılması `file_exists` verir. Salt okunur bir dosya üzerinden yazmak `bad_file_descriptor` verir. Hatalar exception olarak değil, `std::error_code` olarak gelir.

#### Test `an_open_can_refuse_a_symlink`
`no_follow` ile bir symlink `too_many_symbolic_link_levels` (`ELOOP`) verir, gerçek bir dosya açılır. O olmadan symlink açılır.

#### Test `paths_can_be_made_renamed_and_removed`
`make_directory`, aç + 12 baytlık bir dosya yaz, `rename`, `status` (boyut 12, dizin değil), bir dizinin `status`'ü, eski adın `status`'ü no-such-file verir, dosyayı `remove` et, sonra dizin için `remove(..., true)` (sondaki `true`, bu testte kullanıldığı gibi özyinelemeli (recursive) bayraktır). Üç `steps` sayılır ve klasör gitmiştir.

#### Test `a_folder_can_be_synced`
Klasör yolunu `.directory = true` ile açar ve `sync(cb, false)` çağırır. (`false`, `sync`'in ikinci argümanıdır; belirsiz: tam anlamı, muhtemelen yalnızca veri senkronu (data-only sync), fs kodundaki `File::sync`'e bak.)

#### Test `a_dropped_file_stops_its_calls_safely`
Kapsamın sonunda ölen veriden sekiz adet 8 MB'lık yazma başlatılır ve `File` aynı kapsamda bırakılır. Sonra `run`: hiçbir callback çağrılmaz (`called` false). Yorum, kernel'in durdurmadan sonra veriyi okumaması gerektiğini, bu yüzden yıkıcının iptal edip beklemesi gerektiğini söyler.

#### Test `a_callback_can_drop_its_own_file`
Bir yazma callback'i `unique_ptr<File>`'ı `reset` eder ve ondan sonra bir `sync` sıraya konmuştur. Yalnızca 1 çağrı olur (sync hiç raporlamaz), çökme yok.

#### Test `a_moved_file_keeps_working`
Bir yazma başlat, ikinci bir `File` move-construct et. Yazma 5 baytla biter; eski nesnenin `fd() == -1`'dir; yenisinin geçerli bir fd'si vardır ve `pending() == 0`.

#### Test `two_loops_share_one_file`
Sahip bir dosya açar. Başka bir thread kendi `Loop`'unu kurar ve `File borrowed(loop, owner.fd(), false)` yapar (`false`: sahip olma, fd'yi kapatma anlamına gelir) ve 4096 offset'ine 4096 bayt yazar. Sonra sahip ilk kısmı yazar ve 8192 baytın hepsini okur. İçerik eşit ve sahibin fd'si hâlâ açıktır (`fcntl F_GETFD`).

### `Tsunagi/tests/net/file_test.cpp` — bir TCP stream üzerinden dosya göndermek

`Stream::send_file`'ı test eder (dosya, halkanın içinde, dosyadan sokete `splice` ile bir pipe üzerinden geçer; "splice" adı son testin bir yorumunda geçer). İki overload kullanılır: yola göre (`send_file(path, [callback])`) ve offset ve uzunluklu fd'ye göre (`send_file(fd, offset, length, [callback])`).

#### `kSmallLoop` ve `class TempFile` (anonim namespace)
`TempFile`, `mkstemp` ile bir dosya yaratır (`path_` `/tmp/tsunagi_test_XXXXXX`'tir), yapıcıda verilen veriyi `write_all` ile yazar ve yıkıcıda fd'yi kapatıp dosyayı `unlink` eder. `fd()` ve `path()` erişim verir. Yol tamponu 32 karakterdir, 25 karakterlik kalıp için yeterlidir.

#### Test `file_by_path_arrives_whole`
8 MB rastgele veri, `send_file(path, cb)`; bir okuyucu thread `read_all` ile 8 MB okur. Callback sonucu boyuta eşittir ve baytlar eşleşir.

#### Test `part_of_a_file_is_sent`
`send_file(fd, 1000, 5000, cb)`, 1000'den 5999'a kadar baytları gönderir; callback sayısı 5000; alınan `data.substr(1000, 5000)`'e eşittir.

#### Test `file_takes_its_turn_between_writes`
`write("head", Coalesced)`, `send_file(path)`, `write("tail", Coalesced)` birlikte sıraya konur. Karşı taraf head + dosya + tail'i bu sırayla almalıdır. Bir stream'in yazmaları, ortada bir dosya olsa bile sırasını korur.

#### Test `empty_file_finishes`
Boş bir dosya: callback bir kez, sayı 0 ile çağrılır.

#### Test `short_file_reports_what_it_sent`
5 baytlık dosya, 100 istenir: callback 5 verir (hata değil) ve `pending_bytes()` 0'dır.

#### Test `missing_file_throws`
Var olmayan bir yolun `send_file`'ı hemen `ENOENT` koduyla `std::system_error` fırlatır (callback üzerinden değil).

#### Test `broken_connection_fails_the_file`
İstemci önce kapatır (artı 10 ms uyku), sonra 8 MB'lık `send_file`: callback tam bir kez hata alır ve `pending_bytes()` 0'dır.

#### Test `closing_cancels_a_file`
32 MB'lık dosya, karşı taraf hiç okumaz (yalnızca soket tamponunu doldurur). Stream, loop'a bir tick ile durması söylendikten sonra yok edilir. Sonra `shutdown(client, SHUT_RDWR)` ve yeniden `run`: callback bir kez hata ile çağrılmış olmalıdır. Yorum, bloklanmış bir splice'ın da bitmesi gerektiğini söyler.

## Ayarlar, sabitler ve sınırlar

| Ad | Değer | Anlamı |
|---|---|---|
| `kPort` (hello_http, multithread_http) | 8080 | Örneklerin HTTP portu. İkisi de aynı portu kullanır, bu yüzden yalnızca birini çalıştırın. |
| `kPort` (udp_echo) | 9000 | UDP echo portu |
| `kPort` (udp_sockperf) | 9001 | sockperf portu |
| `kEntries` | 256 (HTTP), 1024 (UDP) | loop başına io_uring halka boyutu |
| `kBufferCount` / `kBufferSize` | 1024 / 2048 (echo), 1024 / 512 (sockperf) | UDP örneklerinin receive tampon halkası |
| `kMaxWorkers` | 16 | UDP worker thread'lerinin üst sınırı |
| worker count | 16 sabit (multithread_http), `clamp(hardware_concurrency/2, 1, 16)` (UDP) | thread'ler |
| `kCpu` | 0 | hello_http loop'unun CPU'su |
| `kHeaderSize` / `kFlagsOffset` | 14 / 9 | sockperf paket boyutu alt sınırı ve bayrak baytı |
| `kClientFlag` / `kPongFlag` | 0x01 / 0x02 | sockperf bayrak bitleri |
| her testin `TIMEOUT`'u | 120 s | ctest zaman aşımı (`tsunagi_add_test`) |
| `RUN_SERIAL` | TRUE | ctest iki testi hiç birlikte çalıştırmaz (kilitli bellek sınırı) |
| `kFdRetries` / `kFdRetryUs` (support/test.cpp) | 100 / 1000 us | bir testten sonra kernel'in halka FD'lerini kapatmasını beklemek |
| `kRetries` / `kRetryUs` (support/loop.cpp) | 300 / 10000 us | ENOMEM olduğunda `open_loop` yeniden denemeleri |
| `kMaxCheckedFd` (support/net.cpp) | 4096 | `open_fds` bunun altındaki FD numaralarına bakar |
| `kWriteSmallSize` / `Medium` / `Large` | 4 KB / 64 KB / 1 MB | write pool boyut sınıfları (`include/tsunagi/core/options.hpp` içinden) |
| `kTinyPool` | 2 küçük, 1 orta, 1 büyük, overflow limiti 8192 | write_pool_test havuzu |
| `kRegisteredPool` | 8 küçük, 2 orta, 0 büyük, kayıtlı tamponlar | zero copy fixed testleri için havuz |

## Isıran şeyler

- `ulimit -l` (kilitli bellek), aynı kullanıcının halkaları ve zero copy gönderimleri arasında paylaşılır. Bu yüzden her test tek başına çalışır (`RUN_SERIAL`). Kullanıcının başka programları onu tutuyorsa `Loop` ENOMEM fırlatır. `open_loop` kullanan testler yeniden dener ve sonra atlar; `Loop`'u doğrudan kuran testler başarısız olur. `RUN_SERIAL`'ı kaldırmayın.
- Her test sızan dosya tanıtıcıları için kontrol edilir: testten sonra `open_fds()` 100 ms içinde eski sayıya dönmelidir (`fds_are_back`). Bir fd sızdıran test yalnızca o testi değil, tüm çalıştırılabilir dosyayı abort ettirir. Bir soket testinin sonunda her zaman `::close(pair.client)` yapın.
- `open_fds` yalnızca 4096'nın altındaki fd'leri sayar.
- İlk başarısız `TSUNAGI_CHECK` çalıştırılabilir dosyayı abort eder. O dosyanın sonraki testleri çalışmaz.
- Testler kaynak sırasıyla çalışır. Bazı testler temiz bir durum varsayar; testler arasında global değişken paylaşmayın.
- Zamanlayıcı testleri gerçek zaman kullanır (10 ile 60 ms pencereler). Çok yüklü bir makinede `every_keeps_its_period` (üst sınır 260 ms) ve `catch_up_mode_runs_missed_ones` (üst sınır 95 ms) kararsız (flaky) olabilir.
- `hugetlb_mode_uses_huge_pages` ve `hugetlb_mode_fails_above_the_pool` makineye bağlıdır (huge page havuzu). Başarısız olmak yerine atlarlar ya da ENOMEM/EINVAL'ı kabul ederler.
- `a_loop_can_go_once_its_post_ran` bir yarış testidir; yalnızca çökme ya da sanitizer ile başarısız olur, bu yüzden arada ASan/TSan ile çalıştırın.
- Yabancı bir thread'den `loop.wait()` çağıran bir test thread'inin exception alması beklenir: bir `Loop` tek bir thread'e aittir (`other_thread_is_rejected`). `post` tek thread-safe giriş noktasıdır.
- Örnekler: HTTP örnekleri istek boyutunu hiç sınırlamaz, gövdeleri hiç ayrıştırmaz (parse); birer demodur. `multithread_http`, N numaralı worker'ı N numaralı CPU'ya sabitler ve huge page ister, bu yüzden küçük makinelerde başarısız olabilir (yakalanır ve worker başına yazdırılır).
- İki HTTP örneği aynı 8080 portunu kullanır.
- Bir `Timer`, `Stream` ya da `File`'ı yok etmek bekleyen işini iptal eder. `File::write`'a referansla verilen veri (`a_dropped_file_stops_its_calls_safely` içindeki gibi) callback'e kadar, ya da nesne yok edilene kadar (yıkıcı iptali bekler) hayatta kalmalıdır.

## Nasıl değiştirilir

1. Mevcut bir dosyaya yeni test eklemek: dosyanın sonuna `TSUNAGI_TEST(my_name) { ... }` yazın. `Loop loop(kSmallLoop)` kullanın (test çok kilitli bellek istiyorsa `open_loop`), TCP için `socket_pair()`, kontroller için `TSUNAGI_CHECK`. Başka bir kayda gerek yoktur. Yalnızca onu `./loop_test my_name` ile çalıştırın.
2. Yeni bir test dosyası eklemek: `"tsunagi/tsunagi.hpp"`, `"support/test.hpp"` (gerekirse `support/net.hpp` ya da `support/loop.hpp`) include eden `Tsunagi/tests/<folder>/<name>_test.cpp` dosyasını oluşturun, sonra `Tsunagi/tests/CMakeLists.txt` dosyasına `tsunagi_add_test(<name>_test <folder>/<name>_test.cpp)` satırını ekleyin. Dosyanın kendi `main`'ine ihtiyacı yoktur: `support/test.cpp` içinde vardır.
3. Birkaç testin kullandığı yeni bir yardımcı eklemek: `support/net.hpp` (ya da `support/loop.hpp`) içinde bildirin, eşleşen `.cpp` içinde tanımlayın; ikisi de zaten `tsunagi_test_support` içindedir. Yalnızca bir dosyanın kullandığı yardımcı, o dosyanın anonim namespace'ine girer.
4. Yeni bir örnek eklemek: mevcut olanlar gibi `Tsunagi/examples/<name>/CMakeLists.txt` yapın (thread kullanıyorsanız `find_package(Threads REQUIRED)`, `add_executable`, `target_link_libraries(... tsunagi ...)`, `-Wall -Wextra`) ve `Tsunagi/CMakeLists.txt` içinde diğerlerinin yanına, "yalnızca alt proje değilse" bloğunun içine `add_subdirectory(examples/<name>)` ekleyin.
5. `LoopOptions`'ın yeni bir seçeneğini ya da yeni bir `HugePageMode`/`SubmitMode`/`WriteMode`'u test etmek: mevcut kalıpları izleyin. Her kernel'de bulunmayabilecek bir mod için `std::system_error`'ı yakalayın, hata kodunun beklediğiniz kodlardan biri olduğunu kontrol edin ve `hugetlb_mode_uses_huge_pages`'in yaptığı gibi `tsunagi::test::skip(reason)` çağırın.
