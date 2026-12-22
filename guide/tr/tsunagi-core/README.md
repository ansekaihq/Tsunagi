# tsunagi-core: modül dizini

## Bu modül nedir

Tsunagi, Linux için C++23 ile yazılmış bir ağ ve dosya motorudur. `tsunagi` adlı statik bir kütüphanedir. `io_uring` üzerine kuruludur.

`io_uring` bir Linux çekirdek özelliğidir. Programın bir kuyruğa istekler yazar (her istek bir SQE, "submission queue entry"). İşi çekirdek yapar. Cevapları ikinci bir kuyruğa çekirdek yazar (her cevap bir CQE, "completion queue entry"). Bu yüzden bir sunucu kendi başına çok az sistem çağrısı yapar.

Tsunagi, `io_uring`'i sarar. Böylece TCP, UDP, timer ve dosya işlerini callback ile yaparsın. Bir iş başlatırsın ve bir fonksiyon verirsin. Fonksiyon sonra, aynı thread'de, sonuçla çağrılır.

Tsunagi oyunlardan bir şey bilmez. Sadece motordur. Bu rehberde geçen kelimeler:

- **Ansekai**: oyun backend platformu. Bir main sunucusu, node'ları, room'ları, plugin'leri ve oyun mantığı vardır. Bunların hepsi Tsunagi'nin dışındadır.
- **Tsunagi**: bu kütüphane, `io_uring` ağ motoru.
- **Kura**: nesne deposu (dosya deposu). Dosya okumak ve yazmak için Tsunagi'nin dosya kısmını (`tsunagi::fs`) kullanır.
- **main / node**: Ansekai'nin iki tür sunucusu. Tsunagi hangisinde çalıştığını umursamaz.
- **Loop**: bir thread artı bir `io_uring` ring'i. Tüm Tsunagi nesneleri bir Loop'a aittir.
- **Operation (operasyon)**: çekirdeği bekleyen bir iş türü (accept, recv, yazma, timer, dosya çağrısı).
- **Buffer / WriteBuffer**: alınan baytlar için / göndermek istediğin baytlar için bir bellek bloğu.
- **link, Self packet, world, sync, room, plugin, Kumi**: bunlar Ansekai kelimeleridir. Bu modülde geçmezler.

## Sistemde nerede durur

```
Ansekai (backend)         Kura (nesne deposu)        Tsunagi'nin examples/ ve tests/
   http, link, webtransport,    id ile dosyalar            küçük demo sunucular, test takımı
   storage, gossip, worlds
        \                         |                         /
         +------------------------+-------------------------+
                                  v
                    tsunagi (bu modül): Loop, Timer,
                    tcp::Listener / Stream, udp::UdpSocket, fs::File
                                  v
                    liburing -> Linux çekirdeği (io_uring)
```

- **Kimler çağırır.** `Ansekai` reposunda `backend/src` klasörü `tsunagi/` header'larını include eder (örneğin `http/server.cpp`, `link/server.cpp`, `webtransport/server.cpp`, `storage/storage.cpp`, `network/gossip.cpp`, `worlds/routes.cpp`). `Kura` reposu onu `src/io.cpp`, `src/engine.cpp`, `src/store.cpp`, `src/open.cpp` içinde include eder. Tsunagi'nin kendi `examples/` ve `tests/` klasörleri de onu çağırır.
- **Ne çağırır.** Sadece `liburing` (`pkg-config` ile bulunur) ve Linux çekirdeği. Başka bağımlılığı yoktur.

## Tek resimde nasıl çalışır

```
Loop loop(options)        ring'i, alma buffer'larını, yazma havuzunu, uyandırma eventfd'sini kurar
Listener::listen(...)     bir TCP sunucu soketi açar
listener.on_accept(cb)    bir accept operasyonu başlatır -> SQE
loop.run()                gönder ve bekle; her CQE için ilgili callback çalışır
cb(stream)  ->  stream.on_recv(cb2)  ->  stream.write(...)
```

Tasarımın çoğunu üç kural açıklar:

1. Bir Loop bir thread'e aittir. Kilit yoktur. Başka thread'den sadece `Loop::post` çağrılabilir.
2. Çekirdeğin kullandığı bellek callback'e kadar yaşamalıdır. Bu yüzden buffer'lara (`Buffer`, `WriteBuffer`) Tsunagi sahip olur ve iş bitince geri alır.
3. Çekirdek isteği hâlâ tutarken yok edilen nesne "durdurulmuş" sayılır. Loop, isteği son CQE gelene kadar canlı tutar. Çekirdek hiçbir zaman serbest bırakılmış belleğe dokunmaz.

## Dosya tablosu

Her satır, bir dosyanın ayrıntılı olarak nerede anlatıldığını söyler. Ayrıntılı metin iki bölüm dosyasındadır: [part-1](part-1.md) (build dosyası, tüm genel header'lar, `core` kaynakları) ve [part-2](part-2.md) (yazma havuzu, dosyalar, adres, soketler, TCP, UDP kaynakları). Bölüm 2'de sadece bildirim olarak geçen header'lar bölüm 1'dedir.

| Dosya (`Tsunagi/` altında) | Ne içerir | Ayrıntı |
|---|---|---|
| `CMakeLists.txt` | statik kütüphaneyi, seçenekleri, testleri ve örnekleri derler | [part-1](part-1.md#tsunagicmakeliststxt--tsunagi-kütüphanesini-derler) |
| `include/tsunagi/tsunagi.hpp` | tüm genel API için tek include | [part-1](part-1.md#tsunagiincludetsunagitsunagihpp--şemsiye-header) |
| `include/tsunagi/net/tcp.hpp, net/udp.hpp` | TCP ve UDP için küçük şemsiye headerlar | [part-1](part-1.md#tsunagiincludetsunaginettcphpp-ve-netudphpp--küçük-şemsiye-headerlar) |
| `include/tsunagi/core/options.hpp` | LoopOptions, tüm ayar enumları ve varsayılanlar | [part-1](part-1.md#tsunagiincludetsunagicoreoptionshpp--bir-loopun-tüm-ayar-düğmeleri) |
| `include/tsunagi/core/completion.hpp` | CQE bekleyen her şeyin tabanı | [part-1](part-1.md#tsunagiincludetsunagicorecompletionhpp--cqe-bekleyen-her-şeyin-tabanı) |
| `include/tsunagi/core/operation.hpp, src/core/operation.cpp` | operasyonların taban sınıfı: arm, stop, complete | [part-1](part-1.md#tsunagiincludetsunagicoreoperationhpp-ve-srccoreoperationcpp--tüm-soketdosyatimer-operasyonlarının-tabanı) |
| `include/tsunagi/core/callback_operation.hpp` | sonucu kullanıcı callback'ine çevirir | [part-1](part-1.md#tsunagiincludetsunagicorecallback_operationhpp--bir-operasyonun-sonuçlarını-callbacke-çevirir) |
| `include/tsunagi/core/loop.hpp, src/core/loop.cpp` | olay döngüsü ve ring'i | [part-1](part-1.md#tsunagiincludetsunagicoreloophpp-ve-srccoreloopcpp--olay-döngüsü-event-loop) |
| `include/tsunagi/core/page_memory.hpp, src/core/page_memory.cpp` | mmap belleği, istenirse huge page | [part-1](part-1.md#tsunagiincludetsunagicorepage_memoryhpp-ve-srccorepage_memorycpp--mmap-ile-gelen-bellek) |
| `include/tsunagi/core/buffer.hpp, src/core/buffer.cpp` | alınan bayt bloğu (RAII) | [part-1](part-1.md#tsunagiincludetsunagicorebufferhpp-ve-srccorebuffercpp--alınan-baytlar) |
| `include/tsunagi/core/buffer_ring.hpp, src/core/buffer_ring.cpp` | çekirdeğin seçtiği buffer ring'i | [part-1](part-1.md#tsunagiincludetsunagicorebuffer_ringhpp-ve-srccorebuffer_ringcpp--çekirdeğin-içinden-seçtiği-bufferlar) |
| `include/tsunagi/core/buffer_operation.hpp, src/core/buffer_operation.cpp` | recv operasyonlarının tabanı, park etme | [part-1](part-1.md#tsunagiincludetsunagicorebuffer_operationhpp-ve-srccorebuffer_operationcpp--recv-operasyonlarının-tabanı) |
| `include/tsunagi/core/timer.hpp, src/core/timer.cpp` | Timer: after, every, atla ya da yakala | [part-1](part-1.md#tsunagiincludetsunagicoretimerhpp-ve-srccoretimercpp--timerlar) |
| `include/tsunagi/core/write_budget.hpp, src/core/write_budget.cpp` | kuyruktaki baytları sayar, üst ve alt sınır | [part-1](part-1.md#tsunagiincludetsunagicorewrite_budgethpp-ve-srccorewrite_budgetcpp--kuyruktaki-baytları-sayar) |
| `include/tsunagi/core/write_pool.hpp` | WriteBuffer, WriteStats, WritePool bildirimleri | [part-1](part-1.md#tsunagiincludetsunagicorewrite_poolhpp--giden-veri-için-bellek-writebuffer-writestats-writepool-sınıf-gövdeleri-havuzun-cppsi-bu-bölümde-değil) |
| `src/core/write_pool.cpp` | giden veri havuzu, heap taşması | [part-2](part-2.md#srccorewrite_poolcpp--giden-veri-için-bellek-writebuffer-writepool) |
| `include/tsunagi/fs/file.hpp` | File, OpenOptions, FileStatus, yol çağrıları (header) | [part-1](part-1.md#tsunagiincludetsunagifsfilehpp--ring-üzerinden-dosyalar-burada-yalnızca-header-srcfsfilecpp-bu-bölümde-değil) |
| `src/fs/file.cpp` | io_uring ile dosya çağrıları | [part-2](part-2.md#srcfsfilecpp--io_uring-ile-dosyalar-file-fileoperation-yol-çağrıları) |
| `include/tsunagi/net/socket.hpp` | Socket taban sınıfı ve enumlar | [part-1](part-1.md#tsunagiincludetsunaginetsockethpp--soketlerin-taban-sınıfı-ve-enumları) |
| `include/tsunagi/net/options.hpp` | ListenOptions, BindOptions | [part-1](part-1.md#tsunagiincludetsunaginetoptionshpp--listenbind-seçenekleri) |
| `include/tsunagi/net/address.hpp` | Address sınıfı (header) | [part-1](part-1.md#tsunagiincludetsunaginetaddresshpp--ip-adresi-artı-port) |
| `src/net/address.cpp` | Address gerçeklemesi | [part-2](part-2.md#srcnetaddresscpp--ipv4ipv6-adresi-address) |
| `src/net/socket.cpp` | FD sahipliği, move, close | [part-2](part-2.md#srcnetsocketcpp--bir-fdye-sahip-taban-sınıf-socket) |
| `include/tsunagi/net/tcp/accept_operation.hpp` | accept operasyonu (header) | [part-1](part-1.md#tsunagiincludetsunaginettcpaccept_operationhpp--accept-operasyonu-header) |
| `src/net/tcp/accept_operation.cpp` | kabul etme, EMFILE'de tekrar | [part-2](part-2.md#srcnettcpaccept_operationcpp--bağlantı-kabul-etme-acceptoperation) |
| `include/tsunagi/net/tcp/listener.hpp` | Listener (header) | [part-1](part-1.md#tsunagiincludetsunaginettcplistenerhpp--tcp-listener-header) |
| `src/net/tcp/listener.cpp` | sunucu soketi kurulumu | [part-2](part-2.md#srcnettcplistenercpp--tcp-sunucu-soketi-listener) |
| `include/tsunagi/net/tcp/recv_operation.hpp` | TCP recv (header) | [part-1](part-1.md#tsunagiincludetsunaginettcprecv_operationhpp--tcp-recv-operasyonu-header) |
| `src/net/tcp/recv_operation.cpp` | TCP alma, duraklatma | [part-2](part-2.md#srcnettcprecv_operationcpp--bayt-alma-recvoperation) |
| `include/tsunagi/net/tcp/write_operation.hpp` | TCP yazma kuyruğu (header) | [part-1](part-1.md#tsunagiincludetsunaginettcpwrite_operationhpp--tcp-yazma-kuyruğu-header) |
| `src/net/tcp/write_operation.cpp` | TCP yazma kuyruğu, zero copy, coalesce, send_file | [part-2](part-2.md#srcnettcpwrite_operationcpp--tcp-yazma-kuyruğu-writeoperation) |
| `include/tsunagi/net/tcp/stream.hpp` | Stream (header) | [part-1](part-1.md#tsunagiincludetsunaginettcpstreamhpp--tcp-bağlantısı-header) |
| `src/net/tcp/stream.cpp` | tek bir TCP bağlantısı | [part-2](part-2.md#srcnettcpstreamcpp--tek-bir-tcp-bağlantısı-stream) |
| `include/tsunagi/net/udp/recv_operation.hpp` | UDP recv (header), Datagram | [part-1](part-1.md#tsunagiincludetsunaginetudprecv_operationhpp--udp-recv-operasyonu-header) |
| `src/net/udp/recv_operation.cpp` | UDP alma, multishot çözme | [part-2](part-2.md#srcnetudprecv_operationcpp--datagram-alma-recvoperation) |
| `include/tsunagi/net/udp/send_operation.hpp` | UDP gönderim kuyruğu (header) | [part-1](part-1.md#tsunagiincludetsunaginetudpsend_operationhpp--udp-gönderme-kuyruğu-header) |
| `src/net/udp/send_operation.cpp` | UDP gönderim kuyruğu | [part-2](part-2.md#srcnetudpsend_operationcpp--udp-gönderim-kuyruğu-sendoperation) |
| `include/tsunagi/net/udp/udp_socket.hpp` | UdpSocket (header) | [part-1](part-1.md#tsunagiincludetsunaginetudpudp_sockethpp--udp-soketi-header) |
| `src/net/udp/udp_socket.cpp` | UDP soketi | [part-2](part-2.md#srcnetudpudp_socketcpp--udp-soketi-udpsocket) |

Tabloda olmayanlar: `README.md` (proje özeti), `tests/` ve `examples/` (bkz. `tsunagi-tests` modülü, [README](../tsunagi-tests/README.md)).

## Ana kavramlar

- **SQE ve CQE.** Çekirdeğe giden istek ve gelen cevap. `Loop::get_sqe` bir SQE verir, `Loop::reap` CQE'leri okur.
- **Completion.** CQE alabilen her şeyin taban sınıfı (`detail::Completion`). SQE nesnenin adresini taşır, böylece CQE sahibini bulur.
- **Operation.** `prepare`, `finish` ve `discard` olan bir Completion. `arm()` onu ring'e koyar. Bkz. [`operation.hpp`](part-1.md#tsunagiincludetsunagicoreoperationhpp-ve-srccoreoperationcpp--tüm-soketdosyatimer-operasyonlarının-tabanı).
- **Multishot.** Tek bir SQE'nin birçok CQE üretmesi (accept, recv). `IORING_CQE_F_MORE` bayrağı "daha gelecek" demektir.
- **Provided buffers (BufferRing).** Bayt gelince boş bir alma buffer'ını çekirdek seçer. Bkz. [`buffer_ring.hpp`](part-1.md#tsunagiincludetsunagicorebuffer_ringhpp-ve-srccorebuffer_ringcpp--çekirdeğin-içinden-seçtiği-bufferlar).
- **Park etme.** Tüm alma buffer'ları kullanımdaysa recv operasyonu bir `Buffer` yok edilene kadar bekler ("park eder").
- **WritePool ve WriteBuffer.** Giden veri için 4 KiB, 64 KiB ve 1 MiB yuvalara bölünmüş tek büyük bellek bloğu, sınırlı bir heap yedeğiyle. Bkz. [`write_pool.hpp`](part-1.md#tsunagiincludetsunagicorewrite_poolhpp--giden-veri-için-bellek-writebuffer-writestats-writepool-sınıf-gövdeleri-havuzun-cppsi-bu-bölümde-değil).
- **WriteBudget.** Kuyruktaki baytları sayar. `writable()` ve `on_drain`, yavaş bir karşı taraf için ne zaman yavaşlaman gerektiğini söyler.
- **WriteMode.** `Normal` kopyalar, `Zctx` zero copy'dir, `ZctxFixed` kayıtlı bellekten zero copy'dir, `Coalesced` birçok yazmayı tek `sendmsg` ile yollar (sadece TCP).
- **Retire ve release.** `Loop::retire` durdurulmuş operasyonu canlı tutar, `Loop::release` son CQE'den sonra onu serbest bırakır.
- **Direct descriptor (FileMode::Fixed).** Kabul edilen soketler süreç FD tablosunda değil, ring içindeki bir tabloda durur.
- **PortMode::Shared.** `SO_REUSEPORT`: birçok Loop aynı portu dinler, bağlantıları çekirdek dağıtır.
- **Hatalar.** Kurulum çağrıları (`Loop`, `Listener::listen`, `UdpSocket::bind`) `std::system_error` fırlatır. Sonradan olan işler hatayı callback ile, `std::expected` tarzı bir sonuçla bildirir.

## Yeni gelen için okuma sırası

1. [part-1](part-1.md) içinde "Bu bölüm nedir" ve "Baştan sona nasıl çalışır". Sonra [`options.hpp`](part-1.md#tsunagiincludetsunagicoreoptionshpp--bir-loopun-tüm-ayar-düğmeleri).
2. [`loop.hpp / loop.cpp`](part-1.md#tsunagiincludetsunagicoreloophpp-ve-srccoreloopcpp--olay-döngüsü-event-loop): kalp burası. `Loop::Loop`, `run`, `wait`, `reap`, `post` kısımlarını oku.
3. [`operation.hpp`](part-1.md#tsunagiincludetsunagicoreoperationhpp-ve-srccoreoperationcpp--tüm-soketdosyatimer-operasyonlarının-tabanı) ve [`completion.hpp`](part-1.md#tsunagiincludetsunagicorecompletionhpp--cqe-bekleyen-her-şeyin-tabanı): bir iş nasıl kurulur, biter ve durdurulur.
4. [`buffer.hpp`](part-1.md#tsunagiincludetsunagicorebufferhpp-ve-srccorebuffercpp--alınan-baytlar), [`buffer_ring.hpp`](part-1.md#tsunagiincludetsunagicorebuffer_ringhpp-ve-srccorebuffer_ringcpp--çekirdeğin-içinden-seçtiği-bufferlar), [`buffer_operation.hpp`](part-1.md#tsunagiincludetsunagicorebuffer_operationhpp-ve-srccorebuffer_operationcpp--recv-operasyonlarının-tabanı): alınan baytlar nasıl gelir, bellek nasıl geri döner.
5. [`timer.hpp`](part-1.md#tsunagiincludetsunagicoretimerhpp-ve-srccoretimercpp--timerlar): küçük ve eksiksiz bir operasyon. İyi bir alıştırma.
6. [part-2](part-2.md): yazma havuzu ([`write_pool.cpp`](part-2.md#srccorewrite_poolcpp--giden-veri-için-bellek-writebuffer-writepool)) ve bütçe ([`write_budget.cpp`](part-2.md#srccorewrite_budgetcpp--kuyruk-bayt-sayacı-writebudget)).
7. TCP: [`listener.cpp`](part-2.md#srcnettcplistenercpp--tcp-sunucu-soketi-listener), [`stream.cpp`](part-2.md#srcnettcpstreamcpp--tek-bir-tcp-bağlantısı-stream), sonra yazma kuyruğu [`write_operation.cpp`](part-2.md#srcnettcpwrite_operationcpp--tcp-yazma-kuyruğu-writeoperation). En zor dosya budur; en sona bırak.
8. UDP: [`udp_socket.cpp`](part-2.md#srcnetudpudp_socketcpp--udp-soketi-udpsocket). Dosyalar: [`file.cpp`](part-2.md#srcfsfilecpp--io_uring-ile-dosyalar-file-fileoperation-yol-çağrıları).
9. En sonda her bölümün sonundaki "Isıran şeyler" ve "Nasıl değiştirilir" kısımları ve [ARCHITECTURE.tr.md](../../../src/ARCHITECTURE.tr.md).

İngilizce sürüm: [../../en/tsunagi-core/README.md](../../en/tsunagi-core/README.md).
