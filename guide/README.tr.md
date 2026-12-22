# Tsunagi rehberi

İngilizce: [README.md](README.md).

Bu, Tsunagi için okuma rehberidir: Ansekai'nin ağ ve dosya motoru: Linux `io_uring` üzerinde statik bir C++23 kitaplığı. HTTP'yi veya oyunları bilmez. Her modülün bir klasörü, bir dizin sayfası (`README.md`) ve her sembolü sade sözlerle anlatan parça dosyaları vardır; İngilizce (`en/`) ve Türkçe (`tr/`). Her modülün sistem düzeyindeki görünümü kendi `ARCHITECTURE.tr.md` dosyasındadır.

## Modüller

### Modules

| Modül | İngilizce | Türkçe | Mimari | Ne olduğu |
|---|---|---|---|---|
| `tsunagi-core` | [en](en/tsunagi-core/README.md) | [tr](tr/tsunagi-core/README.md) | [EN](../src/ARCHITECTURE.md) / [TR](../src/ARCHITECTURE.tr.md) | io_uring döngüsü, soketler, akışlar ve dosyalar. |
| `tsunagi-tests` | [en](en/tsunagi-tests/README.md) | [tr](tr/tsunagi-tests/README.md) | [EN](../tests/ARCHITECTURE.md) / [TR](../tests/ARCHITECTURE.tr.md) | Her test ayrı bir program, tek tek çalışır. |

## Okuma sırası

1. `tsunagi-core`: buradan başla.
2. `tsunagi-tests`.
Sonra ilk değişiklikten önce kök README ve `CONTRIBUTING.tr.md` oku.

## Katkı

Bir şeyi değiştirmeden önce [CONTRIBUTING.tr.md](../CONTRIBUTING.tr.md) oku; bu rehberin nasıl güncel tutulacağını da anlatır.
