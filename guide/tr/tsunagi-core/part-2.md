# tsunagi-core — bölüm 2: yazma havuzu, dosyalar, adresler, soketler, TCP ve UDP

## Bu bölüm nedir

Tsunagi, Ansekai projesinin ağ motorudur (Ansekai oyun arka ucudur (backend); Tsunagi onun altındaki io_uring motorudur). io_uring bir Linux çekirdek özelliğidir: istekleri (SQE, "submission queue entry", gönderim kuyruğu girdisi) bir halkaya (ring) koyarsınız, çekirdek bunlar üzerinde çalışır ve cevapları (CQE, "completion queue entry", tamamlanma kuyruğu girdisi) ikinci bir halkaya koyar. Bir `Loop`, tek halkası olan tek bir iş parçacığıdır (thread). Bu bölümdeki her şey bir loop iş parçacığında çalışır ve geri çağırma (callback) tabanlıdır: bir işi başlatır ve bir fonksiyon verirsiniz; fonksiyon sonuçla birlikte daha sonra çağrılır.

Bu bölüm çekirdek kütüphanenin ikinci yarısını kapsar (`tsunagi-core` içindeki `src` dosyaları, 1. parça): (1) giden veri için bellek havuzu (`write_pool.cpp`), (2) eşzamansız dosya çağrıları (`fs/file.cpp`, nesne deposu Kura tarafından kullanılır), (3) IP adres sınıfı ve soket taban sınıfı, (4) TCP: dinleyici (listener), kabul etme (accept), alma (receive), akış (stream), kuyruğa alınmış yazmalar ve (5) UDP: alma, gönderme, soket. İlk yarıdaki dosyalar (loop, tamponlar, zamanlayıcılar, işlem taban sınıfı, `write_budget.cpp`, ...) bölüm 1'de anlatılır. Burada `write_budget.cpp` dosyasını yalnızca soketler kullandığı için okudum; kısa olduğundan dosyalar kısmında yardımcı olarak anlatıyorum.

Her yerde geçerli kurallar: nesneler kendi loop'larının iş parçacığına aittir (kilit yok), çekirdeğe verilen bellek callback'e kadar yaşamalıdır ve çekirdek hâlâ bir isteği tutarken yok edilen bir nesne "durdurulmuş" (stopped) olur: loop, isteği son CQE gelene kadar canlı tutar.

## Baştan sona nasıl çalışır

TCP'de dinleme ve alma:

```
Listener::listen -> open(): socket, options, bind, listen   (throws on error)
Listener::on_accept(cb) -> CallbackAccept (AcceptOperation) -> arm()
   kernel accepts -> AcceptOperation::finish -> Stream(loop, fd, direct_) -> cb(Stream)
Stream::on_recv(cb) -> CallbackRecv (RecvOperation) -> arm()
   kernel fills a provided buffer -> RecvOperation::finish -> buffers.take -> cb(Buffer)
```

TCP'de yazma:

```
Stream::write(...) -> write_operation() creates WriteOperation once
   -> WriteOperation::write -> enqueue(): push_back, budget_.add, arm() if idle
   prepare(): SQE for the FRONT write only (one SQE at a time = order is kept)
   finish() -> advance(): pop finished writes, budget_.remove, arm() again, call callbacks, then the drain callback
```

UDP aynı yapıdadır: `UdpSocket::on_recv` bir `RecvOperation` (recvmsg) oluşturur, `send_to` ise bir `SendOperation` içine kuyruğa alır.

Dosyalar: `File::open` (yol çağrısı, `retire` ile loop'a ait) bir `File` verir; `read`/`write`/`sync` dosyanın `State::operations` içinde saklanan bir `FileOperation` oluşturur; iş bitince kendini kaldırır ve callback'inizi çağırır.

Yazma belleği: `Loop::allocate(size)` (loop.cpp içinde, bölüm 1) `WritePool::allocate` çağrısını yapar; `WriteBuffer` içini doldurur ve `Stream::write` / `UdpSocket::send_to` / `File::write` çağrısına verirsiniz. Tampon yok olduğunda `WritePool::release` ile havuza geri döner.

## Dosyalar

### `src/core/write_pool.cpp` — giden veri için bellek (WriteBuffer, WritePool)

Veri gönderdiğinizde çekirdek veriyi doğrudan sizin belleğinizden okur, bu yüzden bellek gönderim bitene kadar yerinde durmalıdır. `WritePool`, üç boyutta yuvalara (slot) bölünmüş (küçük 4 KB, orta 64 KB, büyük 1 MB; sayılar `LoopOptions` içinden gelir) tek bir büyük mmap bölgesine sahiptir. Bir boyut sınıfı boş olduğunda ya da veri büyük bir yuvadan büyük olduğunda `malloc` kullanılır, ama yalnızca `write_overflow_limit` bayta kadar. Bölge tek blok olduğu için halkaya kaydedilebilir (sabit tamponlar, fixed buffers; `WriteMode::ZctxFixed` tarafından kullanılır). "Mmap bölgesi" ile ilgili işi `PageMemory` (bölüm 1) yapar ve bu sınıf büyük sayfaları (huge pages) kullanabilir.

#### Dosya düzeyindeki using satırları ve `kHeapClass` sabiti
`kHeapClass = -1`, belleğin bir yuvadan değil heap'ten geldiğini belirten "boyut sınıfı" numarasıdır. `using` satırları kısa isimlerdir. Bu dosyaya özeldir.

#### `region_size(options)` (anonim isim alanı)
Üç sınıf için `count * slot size` değerlerini toplar. Yalnızca `WritePool` kurucusunda mmap bölgesinin boyutunu belirlemek için kullanılır.

#### `WriteBuffer::WriteBuffer()` (varsayılan)
Boş bir tampon: havuz yok, veri yok, boyut 0, kapasite 0, sınıf heap. `File::write` / `PendingWrite` bunu "sahip yok" anlamında kullanır. Yok edilmesi hiçbir şey yapmaz.

#### `WriteBuffer::WriteBuffer(pool, data, capacity, size_class)`
Gerçek tampon, yalnızca `WritePool::allocate` tarafından yapılır. İşaretçiyi alır ve geri verileceği havuzu ve sınıfı hatırlar. Boyut 0 ile başlar.

#### `WriteBuffer::~WriteBuffer()`
`reset()` çağırır, o da belleği havuza geri verir.

#### Taşıma kurucusu ve taşıma ataması
Tamponlar belleğe sahiptir, bu yüzden taşınabilir ama kopyalanamaz (kopyalama başlıkta silinmiştir). Taşıma, havuzu, veriyi, boyutu ve kapasiteyi diğerinden alır (diğeri `std::exchange` ile boş kalır) ve sınıfı kopyalar. Taşıma ataması önce elindekini bırakmak için `reset()` çağırır. Kendine taşıma yok sayılır. Not: taşınmış tampon eski `size_class_` değerini korur ama havuzu yoktur, bu yüzden hiçbir şey geri vermez.

#### `WriteBuffer::append(data)`
Baytları sona kopyalar. Kalan kapasiteye sığmıyorsa `false` döner ve hiçbir şey eklemez. Örnek: kapasite 4096, boyut 4000, 100 bayt eklemek false döner. Salt bellek kopyası, ayırma (allocation) yok.

#### `WriteBuffer::data()`
Doğrudan doldurmak için ham işaretçiyi verir. Doldurduktan sonra ne kadarının kullanıldığını söylemek için `resize` çağırın. Tehlike: sonu değil başı döner (`data()+size()` değil).

#### `WriteBuffer::resize(size)`
Kullanılan boyutu ayarlar. Kapasiteyi aşarsa `false` döner. Baytları sıfırlamaz ve dokunmaz.

#### `WriteBuffer::clear()`
Boyutu 0 yapar ama belleği tutar.

#### `view()`, `size()`, `capacity()`, `pooled()`
Getter'lar. `view()` kullanılan baytlar üzerinde bir `string_view` döner (yazma kuyruklarının gönderdiği budur). `pooled()`, bellek bir yuvaysa (heap değilse) true olur.

#### `WriteBuffer::reset()` (private)
Bir havuzu varsa `pool_->release(data_, capacity_, size_class_)` çağırır ve tüm alanları temizler. Boş tampon (havuz yok) hiçbir şey yapmaz. Yıkıcı ve taşıma ataması tarafından çağrılır. Havuz tampondan uzun yaşamalıdır (başlık der ki: tampon loop'tan önce ölmelidir).

#### `WritePool::WritePool(options)`
`max(region_size, 1)` bayt boyutunda `PageMemory` nesnesini `huge_page_mode` ile oluşturur, `write_overflow_limit` değerini saklar ve üç `SizeClass` girdisi (yuva boyutu + boş liste) kurar. Sonra bölgeyi gezer ve her yuvanın adresini kendi sınıfının boş listesine sırayla ekler: önce tüm küçükler, sonra ortalar, sonra büyükler. mmap başarısız olursa `std::system_error` fırlatır (`PageMemory` içinden). `Loop` kurucusu tarafından oluşturulur (`loop.cpp` içinde `write_pool_ = std::make_unique<detail::WritePool>(options_)`) ve loop onu yıkıcısında serbest bırakır.

#### `WritePool::allocate(size)`
Sınıfları küçük, orta, büyük sırasıyla gezer. `size <= slot_size` olan ve boş listesi dolu olan ilk sınıf, SON boş yuvasını verir (en son boşaltılan, CPU önbelleğinde hâlâ sıcak olan), `pool_allocations` sayacını artırır ve kapasitesi yuvanın tamamı kadar olan (`size` kadar değil) bir tampon döner. Küçük sınıflar boşsa daha büyük sınıfa geçeceğine dikkat edin.
Hiçbir yuva yoksa: kapasite `max(size, 1)` olur (sıfır boyut bile gerçek bir işaretçi ister). `capacity > overflow_limit_ - overflow_bytes` ise `failed_allocations` sayılır ve `std::nullopt` döner. Aksi halde `malloc`; `nullptr` gelirse yine başarısızdır; başarıda `overflow_allocations` sayılır, `overflow_bytes` artar ve heap sınıfında bir tampon döner. Çağıranlar optional'ı kontrol etmelidir (havuz ve sınır doluysa boş alırlar).

#### `WritePool::release(data, capacity, size_class)`
Heap sınıfı: `free` yapılır ve kapasite `overflow_bytes` değerinden çıkarılır. Yuva sınıfı: işaretçi o sınıfın boş listesine geri konur. Çifte iade (double release) için kontrol yoktur.

#### `WritePool::data()`, `size()`
Bölgenin başlangıcı ve boyutu; io_uring'e sabit tampon olarak kaydetmek için.

#### `WritePool::contains(data)`
`string_view` tamamen bölgenin içindeyse true. `Loop::fixed_index` tarafından kullanılır (bölüm 1; `registered_buffers` açık değilse -1 döner, açıksa ve `contains` true ise yazma bölgesinin indeksini döner) böylece gönderimler `send_zc_fixed` kullanabilir.

#### `WritePool::stats()`
Sayaçları döner (`WriteStats`: `pool_allocations`, `overflow_allocations`, `failed_allocations`, `overflow_bytes`). Havuzun çok küçük olup olmadığını gösterirler.

### `src/core/write_budget.cpp` — kuyruk bayt sayacı (WriteBudget)

`WriteOperation` (TCP) ve `SendOperation` (UDP) tarafından kullanılır. Gönderilmeyi bekleyen baytları sayar, böylece kullanıcı yavaş bir karşı taraf için hızını düşürebilir. Yüksek ve alçak olmak üzere iki sınırı vardır (histerezis): yüksek sınırın üstünde soket "yazılabilir değil" olur; ancak alçak sınıra düştükten sonra yeniden yazılabilir olur. Başlıktaki varsayılanlar: `kDefaultHighWater` = 1 MiB, `kDefaultLowWater` = 256 KiB.

#### `set_limits(high, low)`
İki sınırı saklar. low <= high kontrolü yoktur.

#### `on_drain(callback)`
Kuyruk boşaldığında çağrılacak tek bir fonksiyonu saklar (eskisinin yerini alır).

#### `add(bytes)`
`pending_` değerine ekler; `pending_ > high_` ise `full_ = true` yapar.

#### `remove(bytes)`
Çıkarır. `full_` ise ve `pending_ <= low_` ise `full_` temizlenir ve drain callback'inin bir kopyası DÖNER (çağıran, kendi işinden sonra bunu çağırmalıdır). Aksi halde boş bir fonksiyon döner. Alttan taşma (underflow) kontrolü yoktur: eklenenden fazlasını çıkarmak değeri sarar (çağıranlar yalnızca eklediklerini çıkarır).

#### `clear()`
Bekleyen = 0 ve dolu değil. Drain callback'i çağrılmaz.

#### `pending()`, `writable()`
Getter'lar; `writable()` değeri `!full_` dir.

### `src/fs/file.cpp` — io_uring ile dosyalar (File, FileOperation, yol çağrıları)

Okuma, yazma, fsync, açma, silme, yeniden adlandırma, dizin oluşturma ve durum sorgusu; hepsi halka üzerinden. Kura (`Kura/src/open.cpp`, `engine.cpp`) ve fs testleri tarafından kullanılır. İki tür çağrı vardır: açık bir dosya üzerindeki çağrılar (`File` nesnesinin state haritasına ait) ve bir yol üzerindeki çağrılar (onları tutacak bir `File` nesnesi olmadığından `retire` ile loop'a ait).

#### `tsunagi::fs::detail::FileOperation` (sınıf)
Tek bir çağrı. `tsunagi::detail::Operation` (SQE taban sınıfı, bölüm 1) sınıfından türer. `Kind` enum'u: `Read, Write, Sync, Open, Remove, Rename, Folder, Status`. Alanlar: `kind_`, `owner_` (dosyanın `State` nesnesi, yol çağrılarında null), `offset_`, `target_` (okuma tamponu), `data_` (yazma görünümü), `buffer_` (sahip olunan yazma verisini canlı tutan bir `WriteBuffer`), `size_`, `done_` (şimdiye kadar tamamlanan bayt), `flags_`, `mode_`, `path_`, `other_path_` (yeniden adlandırma hedefi), `status_` (bir `statx`) ve `callback_` (dört callback türünün `std::variant` değeri). Çekirdek birçok adım gerektirse bile bir kez biter.

#### `struct File::State`
`loop`, `fd`, `owned` (yok edilirken kapatılsın mı), ve `operations` alanlarını tutar: ham işaretçiden `unique_ptr<FileOperation>` değerine harita (dosya çalışan çağrılarına sahiptir).

#### `error_of(res)` (anonim)
Negatif bir CQE sonucunu (`-errno`) `std::error_code(-res, system_category())` değerine çevirir.

#### `step(left)` (anonim)
Sonraki okuma ya da yazma adımının uzunluğu, en fazla `kMaxStep`.

#### `start_path(loop, operation, callback)` (anonim şablon)
Callback'i saklar, `arm()` çağırır, sonra `loop.retire(operation)` yapar; böylece loop onu `leave()` içindeki `release` çağrısına (veya loop'un sonuna) kadar canlı tutar. `open`, `remove`, `rename`, `make_directory`, `status` tarafından kullanılır.

#### `FileOperation::prepare(sqe)`
SQE'yi türe göre doldurur. Okuma ve yazma `done_` değerinden devam eder: tampon işaretçisi `+ done_`, uzunluk `size_ - done_`, dosya konumu `offset_ + done_` (kısa okuma/yazmalar böyle devam eder). Sync, `flags_` ile `fsync` kullanır. Open, `AT_FDCWD` ile `openat` kullanır. Remove, `unlinkat` kullanır (klasörler için `AT_REMOVEDIR` bayrağı). Rename, `renameat` kullanır. Folder, `mkdirat` kullanır. Status, `STATX_SIZE | STATX_TYPE` isteyen `statx` kullanır. Uzunluk `step(left)` üzerinden geçer, bu `min(left, kMaxStep)` demektir: 2 GiB'den uzun bir çağrı birkaç adımda yapılır ve her adım öncekinin bittiği yerden devam eder.

#### `FileOperation::finish(res, flags)`
CQE'yi çözer:
- `-EAGAIN` / `-EINTR`: `arm()` yeniden çağrılır, çağrı bitmemiştir.
- Okuma/Yazma: `res < 0` bir hata verir. `res == 0` okumada dosya sonudur (`done_` bayt teslim edilir) ama yazmada `EIO` hatasıdır (hiçbir şey taşımayan bir yazma sonsuza kadar döner). Aksi halde `done_ += res`; `done_ < size_` ise kalan için yeniden arm edilir (kısa adım ya da uzun bir çağrının adımlarından biri); değilse `done_` teslim edilir.
- Open: hata, ya da yeni bir `File(loop(), res)` (sahipli).
- Status: hata, ya da `FileStatus{ stx_size, S_ISDIR(stx_mode) }`.
- Geri kalan her şey (sync, remove, rename, folder): `DoneResult` ile başarı veya hata.
`deliver` sonrasında nesne yok olur, bu yüzden bundan sonra `this` e hiçbir şey dokunmamalıdır.

#### `FileOperation::discard(res, flags)`
Durdurulmuş bir çağrının son CQE'si için çağrılır. Başarılı olmuş bir Open ise (`res >= 0`) yeni FD'nin sahibi yoktur, bu yüzden `::close` ile kapatılır. Diğer türlerde serbest bırakılacak bir şey yoktur.

#### `FileOperation::deliver<Callback, Result>(result)` (private şablon)
Callback'i variant içinden dışarı taşır, `leave()` çağırır (bu nesneyi serbest bırakır) ve sonra boş değilse callback'i çağırır. Sıra önemlidir: callback `File` nesnesini yok edebilir.

#### `FileOperation::leave()` (private)
Yol çağrısı (`owner_` null): `loop().release(this)`. Dosya çağrısı: `owner_->operations.erase(this)`. Her iki durumda da nesne burada yok edilir.

#### `File::File(loop, fd, owned = true)`
`State` nesnesini oluşturur. `owned` false ise fd yok edilirken kapatılmaz (birkaç loop aynı FD'yi paylaştığında kullanılır; gerçek sahibi onu açık tutar).

#### `File::File(File&&)` (varsayılan) ve `File::operator=(File&&)`
Taşıma ataması önce mevcut içeriği geçici bir `old` nesnesine taşır (böylece o yok edilir, çağrıları durur ve FD'si kapanır), sonra diğerinin state'ini alır. Kendine taşıma yok sayılır. Taşımadan sonra eski dosyanın state'i yoktur: `fd()` -1, `pending()` 0 olur.

#### `File::~File()`
State yoksa (taşınmışsa) hiçbir şey olmaz. Aksi halde çalışan her çağrı için `owner_` null yapılır ve `Operation::stop(...)` çağrılır; böylece loop onu (ve tamponunu) çekirdeğin son CQE'sine kadar tutar. `Operation::stop` (operation.cpp) bunu yalnızca çağrı arm edilmişse yapar: çağrıyı iptal edilmiş olarak işaretler, loop'tan isteği iptal etmesini ister (`loop->cancel`) ve `loop->retire` a verir; arm edilmemiş bir çağrı doğrudan yok edilir. Durdurulmuş bir çağrının callback'i çağrılmaz (onun yerine `discard` çalışır). Sonra harita temizlenir ve sahipliyse FD kapatılır. Not: `read` çağrısına verdiğiniz okuma tamponuna, `File` yok edilse bile, o son CQE'ye kadar çekirdek yazıyor olabilir; bu yüzden tamponu canlı tutun.

#### `File::open(loop, path, options, callback)` (statik)
Bayrakları oluşturur: her zaman `O_CLOEXEC`. `directory` seçeneği `O_DIRECTORY | O_RDONLY` verir (yalnızca bir klasörü sync etmek için). Aksi halde hem okuma hem yazma varsa `O_RDWR`, yalnızca yazma varsa `O_WRONLY`, değilse `O_RDONLY`. Sonra istenene göre `O_CREAT`, `O_EXCL`, `O_TRUNC` eklenir. Kip (mode) `options.permissions` değeridir (varsayılan 0644). Yol çağrısıdır, bu yüzden `start_path` kullanır. Callback `OpenResult` alır (bir `File` ya da hata).

#### `File::read(offset, buffer, callback)`
`offset` konumundan çağıranın tamponuna okur; tampon dolana ya da dosya sonuna kadar devam eder, dolayısıyla sonuç tampondan yalnızca EOF'ta küçük olabilir. Boş tampon callback'i hemen 0 ile çağırır (işlem saklanmadan önce). Tampon callback'e kadar canlı kalmalıdır. Birçok okuma aynı anda çalışabilir. Çağrıyı `state_->operations` içinde saklar, sonra `arm()`.

#### `File::write(offset, string_view, callback)`
Boş bir `WriteBuffer` ile private olana yönlendirir (veriyi çağıran canlı tutar).

#### `File::write(offset, WriteBuffer, callback)`
Önce tamponun görünümünü alır, sonra tamponu sahip olarak vererek yönlendirir (çağrı havuz belleğini sona kadar canlı tutar).

#### `File::write(offset, string_view, WriteBuffer owner, callback)` (private)
Her iki yazma burada biter. Boş veri callback'i 0 ile çağırır. Aksi halde `Write` çağrısını kurar, sahibi içeri taşır (`data_` görünümü onun içine işaret eder), saklar ve arm eder. Verinin tamamı yazılır, gerekirse adımlarla.

#### `File::sync(callback, data_only = true)`
`fsync`; `data_only` ile `IORING_FSYNC_DATASYNC` kullanır (boyut değişmediyse dosya zamanlarını atlar). "Önceden yazılanı" bekler, ama io_uring SQE'leri kendiliğinden sıralamaz (belirsiz: çağıranın önce yazma callback'lerini beklemesi gerekip gerekmediği; başlık yalnızca "önceden yazılan" der).

#### `File::fd()`, `File::pending()`
FD ya da taşınmışsa -1; hâlâ çalışan çağrıların sayısı.

#### `tsunagi::fs::remove(loop, path, callback, folder = false)`
`unlinkat`; `folder` ile boş bir dizini siler. Yol çağrısı.

#### `tsunagi::fs::rename(loop, from, to, callback)`
`renameat`, yeni addaki bir dosya tek adımda değiştirilir (çekirdek davranışı). "Geçici dosyayı yaz, sonra yeniden adlandır" deseni için kullanılır: Kura (`Kura/src/engine.cpp`) geçici bir anlık görüntü (snapshot) dosyasını bu şekilde `snapshot` adına çevirir.

#### `tsunagi::fs::make_directory(loop, path, callback, permissions = 0755)`
`mkdirat`. Varsa EEXIST ile başarısız olur (çekirdek davranışı).

#### `tsunagi::fs::status(loop, path, callback)`
`statx`; `FileStatus{size, directory}` verir.

### `src/net/address.cpp` — IPv4/IPv6 adresi (Address)

`Address`, `sockaddr`, `sockaddr_in`, `sockaddr_in6` birleşiminin (union) etrafında bir sarmalayıcıdır.

#### `Address::Address()`
Büyük `sockaddr_in6` yapısını sıfırlar ve ailesini `AF_INET` yapar. Yani boş bir adres `0.0.0.0:0` dır.

#### `Address::Address(ip, port)`
`inet_pton` ile önce IPv4 dener; olursa portu (ağ sırasında) ayarlar. Olmazsa IPv6 dener, aileyi ve portu ayarlar. İkisi de ayrıştırılamazsa `std::system_error(EINVAL, "inet_pton")` fırlatır. Örnek: `Address("::1", 80)`. `inet_pton` NUL ile biten metin istediği için metin bir `std::string` içine kopyalanır.

#### `Address::Address(addr, size)`
Çekirdeğin yazdığını (örneğin bir karşı taraf adresi) en fazla `sizeof(sockaddr_in6)` bayt olacak şekilde `memcpy` ile kopyalar. Ailenin IPv4/IPv6 olduğunu kontrol etmez (başka aileler `v6()`/`ip()` içinde IPv4 gibi görünür).

#### `Address::any(mode, port)` (statik)
`IpMode::V4` `0.0.0.0` verir, V6 ve Dual `::` verir. (Dual ile V6 farkı sonradan `IPV6_V6ONLY` soket seçeneğiyle belirlenir.) `Listener::listen(port)` ve `UdpSocket::bind(port)` tarafından kullanılır.

#### `Address::ip()`
Adresin metni, `inet_ntop` ile (IPv4'e eşlenmiş IPv6 `::ffff:1.2.3.4` gibi görünür).

#### `Address::port()`
Port, ana makine (host) sırasında.

#### `Address::v6()`
Aile `AF_INET6` ise true.

#### `Address::native()`, `Address::size()`
Sistem çağrıları için işaretçi; boyutu (`sockaddr_in6` ya da `sockaddr_in`).

### `src/net/socket.cpp` — bir FD'ye sahip taban sınıf (Socket)

`Listener`, `Stream`, `UdpSocket` sınıflarının tabanı. Bir FD tutar, yok edilirken kapatır; yalnızca taşınabilir. `kInvalidFd = -1` başlıktadır.

#### `Socket::Socket()` / `~Socket()`
`kInvalidFd` ile başlar. Yıkıcı `close()` çağırır (not: bu sanal bir çağrıdır ama yıkıcı içinde Socket sürümü çalışır; alt sınıflar bu yüzden yıkıcılarında kendi `close()` çağrılarını yapar).

#### Taşıma kurucusu ve taşıma ataması
FD'yi alır (`std::exchange` diğerini `kInvalidFd` ile bırakır). Atama önce mevcut FD'yi kapatır. Kendine taşıma yok sayılır.

#### `Socket::fd()`, `set_fd(fd)`
`set_fd`, aynı FD ise hiçbir şey yapmaz; aksi halde eskisini kapatır ve yenisinin sahipliğini alır.

#### `Socket::release_fd()` (protected)
Kapatmadan sahipliği bırakır ve FD'yi döner. `Stream::close` ve `UdpSocket::close` tarafından FD'yi loop'a daha sonra kapatması için vermekte kullanılır.

#### `Socket::close()`
Açıksa kapatır ve sıfırlar; iki kez çağırmak güvenlidir. Sanaldır (virtual), alt sınıflar tarafından geçersiz kılınır.

### `src/net/tcp/accept_operation.cpp` — bağlantı kabul etme (AcceptOperation)

Accept isteklerini gönderir ve sonuçları çözer. Sonuçların nasıl teslim edileceğine karar vermez: `deliver()` saf sanaldır (pure virtual), `CallbackOperation` onu doldurur (callback tarzı), böylece başka bir API (örneğin coroutine'ler) daha sonra gelebilir.

#### `kRetryDelay`
100 ms. Süreç FD ya da bellek bakımından tükendiğinde yeniden kabul etmeden önce ne kadar beklenecek.

#### `AcceptOperation::AcceptOperation(loop, fd, mode)`
Modu saklar, `loop.options().file_mode == FileMode::Fixed` olduğunda `direct_` değerini true yapar (kabul edilen soketler halkanın doğrudan tanımlayıcı (direct descriptor) tablosuna girer), `retrying_` false olur ve yeniden deneme `Timer` nesnesini kurar.

#### `AcceptOperation::active()`
Çekirdekte arm edilmişse ya da yeniden deneme zamanlayıcısını bekliyorsa true. `Listener::on_accept`, ikinci bir `on_accept` çağrısını reddetmek için bunu kullanır.

#### `AcceptOperation::prepare(sqe)`
Dört durum: doğrudan+multishot (`multishot_accept_direct`), doğrudan+tekli (`accept_direct` ile `IORING_FILE_INDEX_ALLOC`, yuvayı çekirdek seçer), normal+multishot (`SOCK_CLOEXEC`), normal+tekli. Doğrudan tanımlayıcılar FD tablosunda değildir, bu yüzden exec sırasında kapatılacak bir şeyleri yoktur.

#### `AcceptOperation::finish(res, flags)`
`multishot_ended`, işlem artık arm edilmemiş ama mod multishot ise true olur (çekirdek bitirmiştir; bunu her an yapabilir). Başarıyla ya da `-ECONNABORTED` ile bittiyse hemen yeniden arm edilir. `-EMFILE`, `-ENFILE`, `-ENOBUFS` veya `-ENOMEM` ile bittiyse `retrying_` ayarlanır ve zamanlayıcı ile `kRetryDelay` sonra yeniden arm edilir (bu sırada bağlantılar backlog içinde bekler). Sonra teslim edilir: bir hata (`res < 0`, callback yeniden denenebilir olanları bile görür) ya da `Stream(loop(), res, direct_)`. Biten bir multishot üzerindeki diğer hatalarda yeniden arm edilmez, böylece kabul etme durur (başlık: "diğer hatalar onu bitirir").

#### `AcceptOperation::discard(res, flags)`
Hâlâ bir bağlantı almış durdurulmuş bir accept: sızıntı olmaması için bağlantıyı kapatır (doğrudan için `loop().close_fixed(res)`, aksi halde `::close(res)`).

### `src/net/tcp/listener.cpp` — TCP sunucu soketi (Listener)

#### Usings
`CallbackAccept` = `CallbackOperation<AcceptOperation, AcceptResult>`.

#### `Listener::listen(loop, port, options)` ve `listen(loop, ip, port, options)`
İkisi de `open` çağrısını `Address::any(options.ip_mode, port)` ya da `Address(ip, port)` ile yapar. İkinci biçim tek bir yerel adrese bağlanır (örn. `127.0.0.1`); yalnızca yerelde dinleme böyle yapılır. Her başarısızlıkta `std::system_error` fırlatır. Çağıranlar: Ansekai http sunucusu, link sunucusu, eşler (peers) (`Listener::listen`).

#### `Listener::open(loop, address, options)` (private statik)
Adımlar sırasıyla: soketi `SOCK_STREAM | SOCK_CLOEXEC` ile oluştur (`Listener` FD'ye zaten sahip olduğundan sonraki bir fırlatma onu kapatır); IPv6 için `ip_mode == Dual` değilse `IPV6_V6ONLY` true yapılır; `SO_REUSEADDR`; `TCP_NODELAY` (kabul edilen soketler bunu miras alır); `keep_alive_mode == On` ise: `SO_KEEPALIVE`, `TCP_KEEPIDLE`, `TCP_KEEPINTVL`, `TCP_KEEPCNT`; `port_mode == Shared` ise: `SO_REUSEPORT`; `bind`; `listen(backlog)`. Yerel bir lambda olan `set_option`, `setsockopt` başarısız olursa fırlatır. Varsayılanlar `net/options.hpp` içindedir.

#### `Listener::~Listener()`
`close()` çağırır.

#### `Listener::on_accept(callback)`
Kapalıysa `EBADF`, bir accept zaten etkinse `EALREADY` fırlatır. `CallbackAccept` oluşturur ve arm eder. Multishot callback'i çağırmaya devam eder; Single bir kez çağırır.

#### `Listener::close()`
`Operation::stop(operation_)` sonra `Socket::close()`. Çekirdeğin FD'yi kullanmayı bırakması için önce stop gelir.

#### `Listener::proto()`, `Listener::mode()`
`Protocol::Tcp`; accept modu.

### `src/net/tcp/recv_operation.cpp` — bayt alma (RecvOperation)

`BufferOperation` üzerindeki taban sınıf (loop'un "sağlanan tamponlarına" (provided buffers) alan bir istek: çekirdek bir halkadan boş bir tampon seçer, `buf_group`). Üstüne duraklat/sürdür (pause/unpause) ekler.

#### `RecvOperation::RecvOperation(loop, fd, fixed, mode)`
Modu ayarlar, `paused_`, `cancelling_`, `receiving_` hepsi false.

#### `RecvOperation::pause()`
Zaten duraklatılmışsa hiçbir şey yapmaz. `paused_` ayarlanır, arm edilmiş ya da park edilmişse (tampon bekliyorsa) bu `receiving_` içinde hatırlanır. Park edilmişse parktan çıkar. Aksi halde arm edilmişse ve zaten iptal edilmiyorsa `cancelling_` ayarlanır ve loop'tan isteği iptal etmesi istenir. Baytlar sonra çekirdek soket tamponunda bekler ve TCP penceresi karşı tarafı yavaşlatır. Yolda olan bir sonuç yine de gelir. `Stream::pause_recv` tarafından çağrılır (http sunucusu kullanır).

#### `RecvOperation::unpause()`
`paused_` temizlenir. Alıyorduysa ve arm edilmemişse (iptal zaten bitmişse) yeniden arm edilir. İptal hâlâ yoldaysa son CQE (`finish` içinde) onu yeniden başlatır.

#### `RecvOperation::paused()`, `active()`
`active()`, duraklatılmışken ve `receiving_` iken de true olur, böylece duraklatılmışken `on_recv` yeniden çağrılamaz.

#### `RecvOperation::prepare(sqe)`
Multishot: `recv_multishot`; tekli: uzunluğu `buffers.buffer_size()` olan `recv`. İkisi de `IOSQE_BUFFER_SELECT` ve `buf_group` ayarlar, böylece tamponu çekirdek seçer.

#### `RecvOperation::finish(res, flags)`
1. `cancelling_` ise ve artık arm edilmemişse: temizlenir; sonuç `-ECANCELED` ise, duraklatılmamışsa ve alıyorsa yeniden arm edilir, sonra dönülür (teslim yok).
2. `-ENOBUFS`: boş tampon yok. Duraklatılmamışsa `wait_for_buffer()` (kullanıcı tamponları iade edene kadar park eder); duraklatılmışsa: hiçbir şey.
3. Diğer negatifler: hata teslim edilir.
4. Aksi halde, CQE'de `IORING_CQE_F_BUFFER` varsa `buffers.take(id, res, flags)` bir `Buffer` verir; `res == 0` için tampon boş kalır, bu karşı tarafın kapattığı anlamına gelir.
5. Multishot bittiyse (arm edilmemiş), `res > 0` ise ve duraklatılmamışsa yeniden arm edilir.
6. Tampon teslim edilir.

### `src/net/tcp/stream.cpp` — tek bir TCP bağlantısı (Stream)

FD'ye, bir `RecvOperation` ve bir `WriteOperation` nesnesine sahiptir (ikincisi tembelce, ilk kullanımda oluşturulur).

#### Usings
`CallbackRecv` = `CallbackOperation<RecvOperation, RecvResult>`.

#### `Stream::Stream(loop, fd, fixed)`
Loop'u ve `fixed_` değerini saklar (FD halkanın tablosunda bir indekstir) ve `set_fd(fd)` yapar.

#### `Stream::~Stream()`
`close()` çağırır.

#### `Stream::on_recv(callback, mode)`
Kapalıysa `EBADF`, alma etkinse `EALREADY` fırlatır (duraklatılmışken de). `CallbackRecv` oluşturur, arm eder. Varsayılan mod `Multishot`.

#### `Stream::pause_recv()`, `resume_recv()`, `recv_paused()`
Varsa recv işlemine yönlendirir.

#### `Stream::write(string_view, callback, mode)`
Veriyi kopyalamadan kuyruğa alır; veri callback'e kadar canlı kalmalıdır. Callback her yazma için bir kez çağrılır, `close()` sonrasında da (o zaman `ECANCELED` ile). Çağrı sırası gönderim sırasıdır.

#### `Stream::write(Buffer, callback, mode)`
Önce görünümü alır, sonra alınan `Buffer` sahip olarak kuyruğa alır.

#### `Stream::write(WriteBuffer, callback, mode)`
Bir havuz tamponunu (`Loop::allocate`) kuyruğa alır, kuyruk onu tutar.

#### `Stream::send_file(file_fd, offset, size, callback)`
Bir dosya parçasını kuyruğa alır; FD'nin sahibi çağırandır (`owned = false`) ve callback'e kadar açık tutmalıdır.

#### `Stream::send_file(path, callback)`
Dosyayı açar (`O_RDONLY | O_CLOEXEC`), boyutu için `fstat` yapar, `owned = true` ile kuyruğa alır (write operation onu kapatır). `open` / `fstat` hataları için `std::system_error` fırlatır (`fstat` başarısız olursa önce FD'yi kapatır). Not: `write_operation("send_file")` açmadan ÖNCE çağrılır, bu yüzden kapalı bir stream önce `EBADF` fırlatır. Boyut bir kez okunur; dosya sonradan büyür ya da küçülürse, daha kısa bir dosya yazmayı erken bitirir (bkz. `advance_file`).

#### `Stream::shutdown(callback)`
Önceden kuyruğa alınan her şeyden sonra bir "yazma tarafını kapat" (shutdown write side) kuyruğa alır. Alma devam eder; callback kapatma zamanıdır.

#### `Stream::write_operation(name)` (private)
Kapalıysa `EBADF` fırlatır (isim mesaja girer), ilk kullanımda `WriteOperation(loop, fd, fixed)` oluşturur.

#### `Stream::pending_bytes()`, `writable()`, `set_write_limits(high, low)`, `on_drain(callback)`
`WriteBudget` üzerine açılan bir pencere. Henüz write operation yoksa `pending_bytes` 0, `writable` true olur. `set_write_limits` ve `on_drain` write operation'ı oluşturur (ve kapalı stream'de fırlatır).

#### `Stream::close()`
Sıra önemlidir:
1. `reset` = bir sıfır kopya (zero copy) gönderim yoldadır (`zero_copy_in_flight()`); `queued` = alma ya da yazma çekirdekte arm edilmiştir.
2. Recv ve write operation'ları durdur (`Operation::stop`; bitmemiş yazmalar `ECANCELED` ile başarısız olur).
3. Sabit (doğrudan) FD: `loop_->close_fixed(release_fd(), reset)`.
4. FD yoksa: dön.
5. `reset` ise: `SO_LINGER {1, 0}` ayarla, böylece kapatma bir TCP reset gönderir ve sıfır kopya gönderimin tuttuğu sayfaları bırakır (yoksa okumayı bırakmış bir karşı taraf onları sonsuza kadar tutabilirdi).
6. Bir şey kuyruğa alınmışsa: `loop_->close_fd(release_fd())`, iptallerden sonra loop üzerinden kapatma, böylece aynı FD numarasına sahip yeni bir soket eski bir istekten etkilenmez. Aksi halde düz `Socket::close()`.

#### `Stream::proto()`, `Stream::loop()`
`Protocol::Tcp`; loop işaretçisi.

### `src/net/tcp/write_operation.cpp` — TCP yazma kuyruğu (WriteOperation)

Bir `std::deque<PendingWrite>` tutar ve yalnızca öndeki öğeyi, bir seferde tek SQE ile gönderir; böylece yazmalar birbirini geçemez. Türler: `Data`, `File`, `Shutdown`.

#### `kPipeSize`
1 MiB (`1024 * 1024`), bir pipe'ın varsayılan olarak ayrıcalıksız alabildiği en fazla miktar. Aynı zamanda dosya gönderimi için en büyük adım boyutudur.

#### `WriteOperation::WriteOperation(loop, fd, fixed)`
Sayaçları sıfırlar; `pipe_` değeri `{-1, -1}` dir (ilk dosya gönderildiğinde yapılır).

#### `WriteOperation::~WriteOperation()`
Kuyrukta kalan öğelerin sahipli dosyalarını ve pipe uçlarını kapatır.

#### `write(string_view, owner, callback, mode)`
Bir `Data` öğesi oluşturur ve `enqueue(item, data.size())` çağırır.

#### `write(WriteBuffer, callback, mode)`
Aynı, ama öğe tamponu `write_owner` içinde tutar; görünüm taşımadan önce alınmıştır.

#### `send_file(file_fd, owned, offset, size, callback)`
İlk kullanımda pipe'ı `pipe2(O_CLOEXEC)` ile oluşturur; başarısız olursa sahipliyse dosyayı kapatır ve `std::system_error(... "pipe2")` fırlatır. `F_SETPIPE_SZ` ile 1 MiB'a çıkarmayı dener (başarısız olursa yok sayılır). Bir `File` öğesi oluşturur ve `size` bayt ile kuyruğa alır. Dosya gönderimi `splice` ile dosya -> pipe -> soket yolundan gider (kullanıcı alanına kopya yok).

#### `shutdown(callback)`
0 baytlık bir `Shutdown` öğesi kuyruğa alır.

#### `zero_copy_in_flight()`
Arm edilmişse ve öndeki öğe `Zctx` ya da `ZctxFixed` modunda bir `Data` ise true. `Stream::close` tarafından TCP reset kararı için kullanılır.

#### `budget()`
`WriteBudget` nesnesine referans.

#### `enqueue(pending, bytes)` (private)
Arkaya ekler, `budget_.add(bytes)` yapar ve `arm()` işlemini yalnızca zaten arm edilmemişse yapar (aynı anda tek gönderim çalışır).

#### `prepare(sqe)`
`in_flight_ = 1` yapar. `Shutdown`: `shutdown(fd, SHUT_WR)`. `File`: `prepare_file`. Data: henüz gönderilmemiş kısım `rest` (en fazla `kMaxStep` bayt, `advance` arkasında kalanı sonraki SQE ile gönderir) ve `loop().fixed_index(rest)` (bellek kayıtlıysa >= 0). Moda göre: `Coalesced` -> `prepare_coalesced`; indeksli `ZctxFixed` -> `send_zc_fixed`, yoksa `Zctx` yoluna düşer -> `send_zc`; `Normal` -> `send`. Hepsi `MSG_NOSIGNAL` kullanır (SIGPIPE yok).

#### `prepare_file(sqe, pending)`
`piped_ > 0` ise (baytlar pipe'ta bekliyorsa): `piped_` bayt için pipe -> soket `splice`. Aksi halde (`file_start + offset` konumundaki) dosya -> pipe için `min(left, kPipeSize)` bayt `splice`. Her ikisinde de `SPLICE_F_MOVE`.

#### `uses_fixed_file()`
"dosya -> pipe" adımı için false (pipe normal bir FD'dir); aksi halde tabana sorar. Yalnızca soket doğrudan tanımlayıcı olabilir.

#### `prepare_coalesced(sqe)`
`in_flight_ = 0` yapar, sonra `Coalesced` modunda `Data` olan, öndeki en fazla `kMaxCoalesced` (64) ardışık öğeyi `iovecs_` içine alır ve tek bir `sendmsg` verir. `in_flight_` bu SQE içindeki yazma sayısıdır. (`msg_` ve `iovecs_`, çekirdek onları sonra okuyacağı için üyelerdir.)

#### `finish(res, flags)`
1. `IORING_CQE_F_MORE`: sıfır kopya gönderimin ilk CQE'si; `sent_ = res` hatırlanır, bildirim (notification) CQE'si beklenir.
2. Bildirim CQE'si (`IORING_CQE_F_NOTIF`): sonuç olarak `sent_` kullanılır.
3. Bir sıfır kopya modu `-ENOMEM` ya da `-ENOBUFS` aldıysa (kilitli bellek bütçesi bittiyse), öğe `Normal` moda çevrilir ve yeniden denenir.
4. `File` öğesi -> `advance_file(res)`, aksi halde `advance(res)`.

#### `advance_file(res)`
Hata -> `fail`. 1. adım (dosya -> pipe) ve `res > 0`: `piped_ = res`, pipe -> soket adımı için arm edilir. `piped_ == 0` ve `res == 0` ise dosya erken bitmiştir: eksik baytlar bütçeden çıkarılır ve `file_size` şimdiki konuma küçültülür. 2. adım: `piped_ -= res`, `offset += res`, bütçeden `remove(res)`. Daha fazlası varsa (`piped_ > 0` ya da offset < size) yeniden arm edilir ve gerekirse drain çalıştırılır. Aksi halde öğe çıkarılır, sahipliyse dosya kapatılır, sonraki öğe için arm edilir, öğenin callback'i bayt sayısıyla (`done.offset`) çağrılır, sonra drain callback'i. Bir yorum, stream'in nesneyi callback içinde yok edebileceğini, bu yüzden ondan sonra hiçbir şey çalışmaması gerektiğini belirtir.

#### `close_file(pending)`
Sahipliyse FD'yi bir kez kapatır (`file_owned` temizlenir).

#### `advance(res)`
Hata -> `fail`. Aksi halde öndeki `in_flight_` öğeyi gezer: `res` ile tamamen karşılanan bir öğe `done` listesine taşınır ve çıkarılır; kısmen gönderilen bir öğe `offset += remaining` alır ve döngü durur (kısa gönderim, gerisi devam eder). `res == 0` ise ve hiçbir şey bitmediyse, öndeki öğe yine de bitmiş sayılarak çıkarılır (aynı baytlar yeniden istenmesin diye; callback'i boyutundan küçük olan `offset` değerini alır). Sonra `budget_.remove(res)`, daha fazlası varsa arm, biten öğelerin callback'leri kendi `offset` değerleriyle çağrılır, sonra drain. Dikkat: bir callback bu nesneyi yok edebilir.

#### `fail(error)`
Tüm kuyruğu dışarı taşır, kuyruğu ve bütçeyi temizler, `piped_ = 0` yapar, sahipli dosyaları kapatır ve her callback'i `std::unexpected(error_code(error))` ile çağırır. Bir başarısızlıktan sonra kuyruğun geri kalanı gönderilemez (sıra bozulurdu).

#### `discard(res, flags)`
Durdurulmuş bir işlemin son CQE'si: artık arm edilmemişse `fail(ECANCELED)` çağrılır, böylece callback'ler haber alır ve veri serbest bırakılabilir.

### `src/net/udp/recv_operation.cpp` — datagram alma (RecvOperation)

#### `RecvOperation::RecvOperation(loop, fd, mode)`
`msg_` ve `from_` sıfırlanır; `msg_namelen = sizeof(from_)` ayarlanır. Single modunda `msg_name` değeri `from_` e işaret eder (çekirdek adresi oraya doldurur); Multishot modunda adres tamponun içine yazılır, bu yüzden yalnızca boyut gerekir.

#### `prepare(sqe)`
Loop'un grubundan tampon seçimi ile `recvmsg_multishot` ya da `recvmsg`.

#### `finish(res, flags)`
`-ENOBUFS` -> `wait_for_buffer()`. Diğer hatalar teslim edilir. Multishot bir recv onlardan sonra devam eder: bir portun, bir hatanın bitirebileceği bir bağlantısı yoktur; bu yüzden `kRetryDelay` (100 ms) sonra yeniden arm edilir ve bu sırada gelen paketler sokette bekler. Yalnızca `EBADF`, `ENOTSOCK` ve `ECANCELED` sondur. Aksi halde `decode_multishot` ya da `decode_single` ile çözülür, biten bir multishot yeniden arm edilir, `Datagram` teslim edilir. (TCP'den farklı olarak: duraklatma yok ve 0 baytlık boş bir datagram yine de bir datagramdır, "kapandı" değildir.)

#### `decode_multishot(res, id, flags)`
Multishot'ta tampon bir başlıkla (`io_uring_recvmsg_out`) başlar, sonra adres, sonra yük (payload) gelir. `io_uring_recvmsg_validate` ile doğrular, yük işaretçisini bulur, adresi bir `sockaddr_in6` içine kopyalar (en fazla onun boyutu kadar) ve tamponu bir ofset ve yük uzunluğuyla alır, böylece `Buffer` yalnızca yükü gösterir. `truncated`, başlık bayraklarındaki `MSG_TRUNC` değeridir. (Validate sonucunun null olup olmadığı kontrol edilmez; belirsiz: başlık geçersizse ne olacağı.)

#### `decode_single(res, id, flags)`
Tamponda yalnızca yük vardır; adres `from_` içindedir, bayraklar `msg_.msg_flags` içindedir.

### `src/net/udp/send_operation.cpp` — UDP gönderim kuyruğu (SendOperation)

`WriteOperation` gibi, ama her öğe bir hedef `Address` ile birlikte bütün bir pakettir. Bir seferde tek SQE.

#### `SendOperation::SendOperation(loop, fd)`
`sent_ = 0`.

#### `send(string_view, owner, to, callback, mode)` ve `send(WriteBuffer, to, callback, mode)`
Bir öğe ekler (adresin kopyasıyla), `budget_.add(size)` yapar ve boştaysa arm eder. İkincisi havuz tamponunu `write_owner` olarak tutar.

#### `budget()`
Sayaca referans.

#### `prepare(sqe)`
Öndeki öğeye bakar. Kayıtlı indeksli `ZctxFixed`: `send_zc_fixed` artı `send_set_addr`; aksi halde `Zctx` yoluna düşer: `send_zc` + `send_set_addr`. `Normal` ve `Coalesced` (birleştirme yalnızca TCP içindir, burada normal anlamına gelir): `sendto`.

#### `finish(res, flags)`
TCP ile aynı sıfır kopya kuralları: `F_MORE` hatırla, `F_NOTIF` hatırlanan sonucu kullan, `-ENOMEM`/`-ENOBUFS` olursa `Normal` moda dön ve yeniden dene. Sonra `advance(res)`.

#### `advance(res)`
Öndeki öğeyi çıkarır (her zaman, başarıda da başarısızlıkta da: "başarısız bir paket sonrakileri etkilemez"), `budget_.remove(size)`, sonraki için arm eder, callback'i gönderilen bayt ya da hata ile çağırır, sonra drain. Callback nesneyi yok edebilir.

#### `discard(res, flags)`
Arm edilmemişse: kuyruktaki her öğeyi `ECANCELED` ile başarısız yapar, kuyruğu ve bütçeyi temizler.

### `src/net/udp/udp_socket.cpp` — UDP soketi (UdpSocket)

#### `UdpSocket::bind(loop, port, options)` ve `bind(loop, ip, port, options)`
`Listener::listen` gibi; `open` çağrısını `Address::any` ya da verilen bir adresle yapar. Başarısızlıkta fırlatır. Çağıranlar: link sunucusu, webtransport sunucusu, gossip (Ansekai).

#### `UdpSocket::open(loop, address, options)` (private statik)
`SOCK_DGRAM | SOCK_CLOEXEC` oluşturur, IPv6 için `IPV6_V6ONLY` (Dual değilse true), `Shared` ise `SO_REUSEPORT`, `bind`. `std::system_error` fırlatır.

#### `UdpSocket::~UdpSocket()`
`close()`.

#### `UdpSocket::on_recv(callback, mode)`
`EBADF` (kapalı), `EALREADY` (etkin) fırlatır ve mod Multishot iken loop'un `buffer_mode` değeri `Incremental` ise `ENOTSUP` fırlatır (multishot başlığını tamponun başında ister). `CallbackRecv` oluşturur, arm eder.

#### `UdpSocket::send_to(...)` (3 aşırı yükleme)
`string_view` (veriyi çağıran canlı tutar), `Buffer` (alınmış tampon), `WriteBuffer` (havuz tamponu). Her biri `send_operation("send_to")` çağırır ve kuyruğa alır. Varsayılan mod `Normal`.

#### `UdpSocket::send_operation(name)` (private)
Kapalıysa `EBADF` fırlatır; ilk kullanımda `SendOperation` oluşturur.

#### `pending_bytes()`, `writable()`, `set_write_limits()`, `on_drain()`
`Stream` içindekiyle aynı.

#### `UdpSocket::close()`
Recv ya da send arm edilmişse `queued`. İkisini de durdurur. `queued` ise ve loop ile FD varsa: `loop_->close_fd(release_fd())`; aksi halde `Socket::close()`. Burada reset ya da sabit dosya mantığı yoktur (UDP soketleri normal FD'lerdir).

#### `UdpSocket::proto()`
`Protocol::Udp`.

## Ayarlar, sabitler ve sınırlar

| Ad | Değer | Anlam |
|---|---|---|
| `kHeapClass` (write_pool.cpp) | -1 | Heap belleği için boyut sınıfı numarası |
| `kWriteSmallSize` / `Medium` / `Large` | 4 KiB / 64 KiB / 1 MiB | Yazma havuzunun yuva boyutları (options.hpp) |
| `kDefaultWriteSmallCount` / `Medium` / `Large` | 256 / 32 / 4 | Sınıf başına varsayılan yuva sayısı |
| `kDefaultWriteOverflowLimit` | 64 MiB | Yuvalar tükendiğinde yazma tamponları için en fazla heap belleği |
| `kDefaultHighWater` / `kDefaultLowWater` | 1 MiB / 256 KiB | `writable()` / `on_drain` için kuyruk sınırları |
| `kDefaultBacklog` | 4096 | Dinleme kuyruğu (çekirdek bunu `net.core.somaxconn` ile sınırlar) |
| `kDefaultKeepAliveIdle` / `Interval` / `Count` | 60 s / 10 s / 5 | TCP keep alive, yalnızca `KeepAliveMode::On` iken |
| `kRetryDelay` (accept) | 100 ms | EMFILE/ENFILE/ENOBUFS/ENOMEM sonrası bekleme |
| `kRetryDelay` (UDP recv) | 100 ms | Multishot bir recv'in bir hatadan sonra beklemesi |
| `kPipeSize` | 1 MiB | `send_file` için pipe boyutu ve adım boyutu |
| `kMaxCoalesced` | 64 | Tek bir birleştirilmiş `sendmsg` içindeki en fazla yazma |
| `OpenOptions` varsayılanları | read true, gerisi false, permissions 0644 | Dosya açma |
| `kMaxStep` | 0x7ffff000 bayt | Tek bir okuma, yazma ya da gönderme adımının en fazla bayt sayısı |
| `make_directory` varsayılan permissions | 0755 | |
| `WriteMode` | Normal, Zctx, ZctxFixed, Coalesced | Kopya / sıfır kopya / kayıtlı bellekten sıfır kopya / birçok yazma için tek sendmsg (yalnızca TCP) |
| `LoopOptions::file_mode` | Normal / Fixed | Fixed, kabul edilen stream'leri doğrudan tanımlayıcı yapar |
| `LoopOptions::buffer_mode` | Fixed / Incremental | Incremental, UDP multishot recv kullanımını yasaklar |
| `LoopOptions::registered_buffers` | false | `ZctxFixed` modunun `send_zc_fixed` kullanması için gerekir |

## Isıran şeyler

- `write`, `send_to`, `File::read`, `File::write(string_view)` çağrılarına verilen bellek callback'e kadar canlı kalmalıdır. İşlemin belleği kendisinin tutması için `WriteBuffer` ya da `Buffer` aşırı yüklemelerini kullanın.
- `WriteBuffer` loop'undan (havuzdan) önce ölmelidir. Havuz çifte iadeyi kontrol etmez.
- Yuvalar ve 64 MiB taşma sınırı doluysa `WritePool::allocate` `std::nullopt` dönebilir. Bir tamponun kapasitesi istediğinizden büyük olabilir.
- Yazma callback'leri stream'i ya da soketi yok edebilir. Bu yüzden `advance`, `advance_file`, `fail` ve `deliver` önce kendi tüm kayıt işlerini yapar, sonra callback'leri çağırır ve sonrasında hiçbir şeye dokunmaz. Bunları düzenlerken bu sırayı koruyun.
- Bir TCP yazması bütün kuyruk olarak başarısız olur: bir hatadan sonra `fail()` kuyruktaki her şeyi reddeder. UDP başarısızlıkları paket başınadır.
- Kısa gönderimler normaldir; `advance` `offset` konumundan devam eder. `res == 0` bir öğeyi çıkardığında bir yazma callback'i veri boyutundan az bayt bildirebilir.
- Duraklatma: duraklatılmışken `on_recv` `EALREADY` fırlatır, `resume_recv` kullanın. Zaten teslim edilmiş bir sonuç `pause_recv` sonrasında da size ulaşabilir.
- `Stream::close` sırası: önce işlemleri durdur, sonra FD'yi kapat (çekirdekte bir şey varsa loop üzerinden). Önce kapatmak, yeni bir soketin FD numarasını yeniden kullanıp eski istekleri almasına yol açabilir.
- Sıfır kopya gönderimler sayfalarını soketin içinde tutar; biri sürerken kapatmak bilerek bir RST gönderir.
- `Listener` ve `UdpSocket::open` `std::system_error` fırlatır; diğer çağrılar hataları callback'ler üzerinden bildirir.
- Yol üzerindeki dosya çağrılarını loop canlı tutar (`retire`), bu yüzden her şeyi bıraksanız bile çalışırlar; bir `File` üzerindeki dosya çağrıları `File` yok edildiğinde durdurulur (callback'leri çağrılmaz, bkz. `~File`).
- `Address(const sockaddr*, socklen_t)` çekirdeğe güvenir; aile kontrol edilmez.
- UDP multishot recv, `BufferMode::Incremental` ile kullanılamaz (`ENOTSUP` fırlatır).
- `send_file(path)` boyutu başlangıçta bir kez okur.

## Nasıl değiştirilir

1. Yeni bir yazma boyut sınıfı eklemek: sabiti ve sayıyı `include/tsunagi/core/options.hpp` içine ekleyin (sayıyı `LoopOptions` içine de), `region_size` içine ve `src/core/write_pool.cpp` içindeki `WritePool` kurucusunun `classes_` ve `counts` listelerine ekleyin. `allocate`, `classes_` listesini sırayla gezer, bu yüzden onları küçükten büyüğe doğru tutun.
2. Yeni bir dosya çağrısı eklemek (örneğin `truncate`): bir `Kind` değeri ve `FileOperation::prepare` içinde (`src/fs/file.cpp`) bir prepare durumu ekleyin, sonucu `FileOperation::finish` içinde çözün ("geri kalan her şey" dalı zaten bir `DoneResult` verir), sonra `tsunagi::fs::remove` gibi, işlemi kuran ve `start_path` çağıran bir public fonksiyon ekleyin; bunu `include/tsunagi/fs/file.hpp` içinde bildirin.
3. Yeni bir yazma modu eklemek: `include/tsunagi/net/socket.hpp` içindeki `WriteMode` a ekleyin, sonra `WriteOperation::prepare` ve `SendOperation::prepare` içine durumu ekleyin. Her iki `finish` fonksiyonundaki `zero_copy` işlemeyi ve `zero_copy_in_flight` fonksiyonunu kontrol edin.
4. Dinleyiciler için yeni bir soket seçeneği eklemek: alanı `ListenOptions` içine (`include/tsunagi/net/options.hpp`) ve `Listener::open` içine bir `set_option(...)` satırı ekleyin. UDP için aynısını `BindOptions` ve `UdpSocket::open` ile yapın.
5. Yeni bir TCP kuyruk öğesi türü eklemek: `write_operation.hpp` içindeki `Kind` ve `PendingWrite` yapılarını genişletin, `shutdown` gibi bir public `enqueue` sarmalayıcısı, `prepare` içinde bir durum ekleyin ve sonucunu `finish`/`advance` içinde işleyin; ayrıca `fail` ve yıkıcının sahip olduklarını serbest bıraktığından emin olun.
