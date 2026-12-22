# Tsunagi deposuna katkı

İngilizce: [CONTRIBUTING.md](CONTRIBUTING.md). Yardımın için teşekkürler.

Bu depo Ansekai'nin ağ ve dosya motoru: Linux `io_uring` üzerinde statik bir C++23 kitaplığı. HTTP'yi veya oyunları bilmez.

Tsunagi Apache 2.0'dır, bkz. `LICENSE` ve `NOTICE`. İlk pull request'inde Ansekai'nin CLA'sını imzala, bkz. [CLA.md](https://github.com/ansekaihq/Ansekai/blob/main/CLA.md).

## Kurulum

`io_uring` destekli Linux, C++23 derleyici, CMake ve liburing. Halkalar aynı `ulimit -l` değerinden alır.

## Derleme

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
```
`-DTSUNAGI_SANITIZE=ON` builds with the address and undefined behavior sanitizers.

## Test

```sh
ctest --test-dir build --output-on-failure
```
Each test is one program and they run one at a time. Run the suite once with `-DTSUNAGI_SANITIZE=ON` before a change to the loop or the buffers.

## Kod stili

Kurallar `me/STYLE.MD` içindedir: tipler `PascalCase`, fonksiyon ve değişkenler `snake_case`, üyeler sonda alt çizgili `snake_case_`, `enum class` değerleri `PascalCase`, namespace küçük harf (`tsunagi`, `tsunagi::detail`), sabitler `kPascalCase`, makrolar `BÜYÜK_HARF` (`TSUNAGI_ASSERT`). Başlıklar yalnızca gerekeni include eder, kalanı `.cpp`'ye gider. Yorumlar nedenini söyleyen düz İngilizce cümlelerdir. API callback tabanlıdır, tasarım coroutine'e hazır kalır.

## Yeni özellik nasıl eklenir

Herkese açık başlıklar `include/` içinde, kod `src/` içinde, her özellik için `tests/` içinde bir test programı (`CMakeLists.txt` içine kaydet), kullanıcıların görmesi gerekiyorsa `examples/` içinde örnek. Her düzeltme için test ekle, özellikle yarış durumları ve kapanan soketler için.

## Commit mesajları

`me/COMMIT.MD` türleri sıralar: `feat`, `fix`, `perf`, `refactor`, `test`, `docs`, `build`, `ci`, `chore`. Mesaj `tür: yapılan iş`, geçmiş zaman, küçük harf. Örnek: `fix: wrote the wake of a post under its lock so the loop can go as soon as the function ran`. Mesajı İngilizce yaz. Değişikliğini küçük adımlarla commit et, her commit'te tek fikir olsun.

## Pull request kontrol listesi

- [ ] Derleniyor ve yukarıdaki testler geçiyor (yeni davranış veya düzeltme için test ekle).
- [ ] Yukarıdaki stil kurallarına uyuldu, başlıklar ve dosyalar yalnızca gerekeni include ediyor.
- [ ] Changelog'da `Unreleased` altına bir satır eklendi.
- [ ] Değiştirdiğin modülün rehber sayfası güncellendi (aşağıya bak).
- [ ] Hiçbir sürüm numarası değişmedi, etiket atılmadı.
- [ ] Güvenlik etkisi düşünüldü, bkz. [THREAT_MODEL.md](https://github.com/ansekaihq/Ansekai/blob/main/THREAT_MODEL.md) (Ansekai deposunda).
- [ ] Commit mesajları yukarıdaki stile uyuyor.

## Changelog

Bu depoda henüz `CHANGELOG.md` yok. Bir dosya açıldığında her değişiklik `## Unreleased` altına bir satır ekler (başlık yoksa en üste oluştur).

**Kendi başına sürüm yükseltme veya etiket atma.** Sürümleri bakımcı yükseltir ve Unreleased satırlarını yeni bir sürüm bölümünde birleştirir. `package.json`, `CMakeLists.txt` ve benzeri dosyalardaki sürüm numaralarına dokunma.

## Rehber ve nasıl güncellenir

Bu deponun okuma rehberi `guide/` altındadır: bir giriş sayfası ([guide/README.tr.md](guide/README.tr.md)), `guide/en/<modül>/` altında modül başına bir klasör ve `guide/tr/<modül>/` altında Türkçe ikizi, ayrıca her modülün kaynağının yanında `ARCHITECTURE.md` / `ARCHITECTURE.tr.md`. Bir modülü değiştirirsen rehber sayfasını ve mimari dosyasını aynı pull request içinde güncelle, elinden geliyorsa iki dilde (yalnızca birini yazarsan pull request'te belirt). Sade stili koru: nedir, kim kullanır, nereye bakılır, nerede ısırır. Her göreli bağlantının hâlâ bir dosyayı gösterdiğini kontrol et.

## Güvenlik

Tehdit modeli [THREAT_MODEL.md](https://github.com/ansekaihq/Ansekai/blob/main/THREAT_MODEL.md) (Ansekai deposunda) içindedir. Güvenlik sorununu herkese açık issue'da değil, Ansekai deposundaki `SECURITY.md` içindeki e-postaya özel olarak bildir.
