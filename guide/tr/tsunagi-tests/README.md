# tsunagi-tests: modül dizini

## Bu modül nedir

Tsunagi, Ansekai projesinin ağ motorudur. Ansekai oyun backend platformudur. Tsunagi sadece onun altındaki motordur: Linux `io_uring` üzerine kuruludur (io_uring, G/Ç işlerini halka denen ortak bir kuyruğa koyduğun, çekirdeğin de arka planda bitirdiği bir Linux özelliğidir). Tsunagi loop, TCP ve UDP soketleri, timer ve async dosya verir. HTTP, room, plugin ve oyun mantığı Tsunagi'de değil, Ansekai'dedir.

Bu modül iki şeydir:

1. Tsunagi'nin testleri, `Tsunagi/tests` içinde. GoogleTest gibi bir framework yok. Projenin kendi küçük framework'ü var (`tests/support/test.hpp` ve `test.cpp`).
2. `Tsunagi/examples` içinde dört küçük örnek program. Public API'nin nasıl kullanıldığını gösterirler.

## Sistemde nerede durur

```
ctest / bir geliştirici
   |  çalıştırır
   v
test programları (11)  ---bağlanır--->  tsunagi_test_support (tests/support)
   |                                        |
   +---------- ikisi de bağlanır ---->  tsunagi (motor, include/ ve src/)
                                            |
                                            v
                                     Linux çekirdeği (io_uring)
```

- Onu kim çağırır: `ctest` ya da elle `./loop_test` çalıştıran biri. Ansekai bu testleri çağırmaz.
- O neyi çağırır: Tsunagi'nin public API'sini (`Loop`, `Timer`, `Stream`, `Listener`, `UdpSocket`, `File`, write pool) ve test tarafı için düz Linux sistem çağrılarını.
- Sadece Tsunagi en üst CMake projesiyse derlenir (`Tsunagi/CMakeLists.txt` içinde `PROJECT_IS_TOP_LEVEL`). Alt proje olarak (Ansekai içinde) ne test ne örnek derlenir.

## Dosyalar ve nerede anlatıldıkları

| Dosya | Ne içerir | Nerede |
|---|---|---|
| `examples/hello_http/*` | en küçük HTTP sunucusu, tek loop | [part 1](part-1.md#dosyalar) |
| `examples/multithread_http/*` | thread başına bir loop olan HTTP sunucusu | [part 1](part-1.md#dosyalar) |
| `examples/udp_echo/*` | UDP echo sunucusu | [part 1](part-1.md#dosyalar) |
| `examples/udp_sockperf/*` | sockperf'e cevap verir, saniyedeki paketi yazar | [part 1](part-1.md#dosyalar) |
| `tests/CMakeLists.txt` | destek kütüphanesi, `tsunagi_add_test`, 11 kayıt | [part 1](part-1.md#dosyalar) |
| `tests/core/buffer_test.cpp` | receive buffer ring, huge page | [part 1](part-1.md#dosyalar) |
| `tests/core/loop_test.cpp` | olay döngüsü, tick, post, stop | [part 1](part-1.md#dosyalar) |
| `tests/core/timer_test.cpp` | `after`, `every`, skip ve catch-up kipleri | [part 1](part-1.md#dosyalar) |
| `tests/core/write_pool_test.cpp` | yazma buffer havuzu | [part 1](part-1.md#dosyalar) |
| `tests/fs/fs_test.cpp` | async dosyalar | [part 1](part-1.md#dosyalar) |
| `tests/net/file_test.cpp` | TCP stream üzerinden dosya göndermek | [part 1](part-1.md#dosyalar) |
| `tests/net/listener_test.cpp` | TCP `Listener` | [part 2](part-2.md#dosyalar) |
| `tests/net/modes_test.cpp` | tüm motor seçenek birleşimleri | [part 2](part-2.md#dosyalar) |
| `tests/net/socket_test.cpp` | `Address`, taşıma, port, bind adresi | [part 2](part-2.md#dosyalar) |
| `tests/net/stream_test.cpp` | TCP `Stream` | [part 2](part-2.md#dosyalar) |
| `tests/net/udp_test.cpp` | `UdpSocket` | [part 2](part-2.md#dosyalar) |
| `tests/support/loop.hpp`, `loop.cpp` | tekrar deneyen `open_loop` | [part 3](part-3.md#dosyalar), [part 2](part-2.md#dosyalar) |
| `tests/support/net.hpp`, `net.cpp` | düz soket yardımcıları | [part 3](part-3.md#dosyalar) |
| `tests/support/big_buffer.hpp`, `big_buffer.cpp` | 64 MB bellek üzerinde 4 GiB'den uzun bir tampon | [part 3](part-3.md#dosyalar) |
| `tests/support/test.hpp`, `test.cpp` | makrolar, kayıt listesi, `main`, FD sızıntı kontrolü | [part 3](part-3.md#dosyalar) |

Her part dosyasında ayrıca "Baştan sona nasıl çalışır", "Ayarlar, sabitler ve sınırlar", "Isıran şeyler" ve "Nasıl değiştirilir" bölümleri vardır.

Motorun kendisi `tsunagi-core` modülünün rehberinde anlatılır: [part 1](../tsunagi-core/part-1.md), [part 2](../tsunagi-core/part-2.md).

## Ana kavramlar

- **Test kaydı.** `TSUNAGI_TEST(name) { ... }` statik bir fonksiyon ve statik bir `Registration` nesnesi yapar. Nesne `main` başlamadan önce kurulur, adı ve fonksiyonu bir listeye koyar. `main` (`support/test.cpp` içinde) testleri kaynak sırasıyla çalıştırır.
- **`TSUNAGI_CHECK(cond)`.** Yanlışsa dosya, satır ve metni yazar, sonra `std::abort()` çağırır. Release derlemede de çalışır. İlk hata tüm programı öldürür.
- **FD sızıntı kontrolü.** Her testten sonra `main`, açık dosya tanıtıcısı (file descriptor, FD) sayısı eski sayıya dönene kadar (yaklaşık 100 ms) bekler. Sızıntı varsa abort olur.
- **Skip.** `tsunagi::test::skip(reason)` özel bir exception fırlatır. `main` `skip <name>: <reason>` yazar ve devam eder.
- **Dosya başına bir program, sırayla çalışır.** CMake'te `RUN_SERIAL` ve `TIMEOUT 120` var, çünkü ring'ler ve zero copy gönderimleri kullanıcının kilitli belleğini (`ulimit -l`) paylaşır.
- **Düz test tarafı.** Testler karşı taraf için düz bloklayan soket kullanır, böylece bir Tsunagi hatası başka bir Tsunagi hatasının arkasına saklanamaz.
- **Buffer ring kontrolü.** Receive testlerinin sonunda `loop.buffers().available()` buffer sayısına eşit olmalı (sızan buffer yok).
- **İsim filtresi.** `./stream_test close` sadece adında `close` geçen testleri çalıştırır.

## Yeni biri için okuma sırası

1. [part 3](part-3.md): küçük framework ve yardımcılar. Gerisini okumak için bunlar lazım.
2. [part 1](part-1.md): "How it works", sonra en basit testleri görmek için `loop_test` ve `timer_test`.
3. [part 1](part-1.md): API'nin gerçekten kullanıldığını görmek için örnekler.
4. [part 2](part-2.md): `socket_test`, `listener_test`, `stream_test`, `udp_test`, en son `modes_test`.
5. [`tests/ARCHITECTURE.tr.md`](../../../tests/ARCHITECTURE.tr.md): bütün resim ve "nasıl eklenir" tarifleri.
