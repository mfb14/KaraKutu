[English](README.md)

# KaraKutu

Kendiliğinden kapanan ya da yeniden başlayan Windows bilgisayarlar için kara kutu. Saniyede bir ölçüm alır ve her satırı hemen diske yazar. Ani kapanmadan sonraki açılışta, son dakikaların raporunu kendisi çıkarır.

![KaraKutu grafik ekranı, test verisiyle](docs/ekran.png)

*Görüntüdeki değerler test verisidir.*

## Neden

Güç kesilince ya da donanım resetlenince Windows çoğu zaman yalnızca "beklenmeyen kapanma" (Kernel-Power 41, BugcheckCode 0) yazar. O andaki sıcaklık, güç ve yük kaybolur. KaraKutu bunları saklar.

## Özellikler

- Windows hizmeti olarak, oturum açılmadan kayda başlar
- Her satırdan sonra `FlushFileBuffers`: ani kapanmada en fazla son 1-2 saniye kaybolur
- Uyku, normal kapanma ve ani kapanmayı birbirinden ayırır
- Canlı grafikler: 5 dakika, 30 dakika, 3 saat
- Çekirdek sürücüsü yüklemez, ağa bağlanmaz
- C ve Win32 ile yazıldı, tek `.exe`

## Ölçümler nereden geliyor

| Ölçüm | Kaynak | Ek program |
|---|---|---|
| Ekran kartı sıcaklığı, gücü, yükü, frekansı | NVIDIA NVML | Gerekmez |
| İşlemci yükü ve frekansı, RAM kullanımı | Windows | Gerekmez |
| İşlemci sıcaklığı ve gücü | MSI Afterburner ya da HWiNFO64 | Gerekir |
| 12V, 5V, 3,3V, işlemci voltajı | HWiNFO64 | Gerekir |

Bazı ASUS anakartlarda işlemci sıcaklığı ve voltajlar BIOS'un WMI arayüzünden de okunabilir. Bu yol deneyseldir: PRIME B650M-R'da çalışmadı, başka kartta denenmedi.

## Kurulum

1. Programı derle (aşağıda) ya da varsa [Releases](../../releases) sayfasından indir.
2. `KaraKutu.exe`'yi çalıştır, yönetici iznini onayla.
3. İşlemci sıcaklığı için MSI Afterburner'da **Start with Windows** seçeneğini, **Monitoring** sekmesinde de **CPU temperature** ve **CPU power**'ı aç.

Program imzasızdır, Windows SmartScreen uyarabilir. Kaldırmak için: Ayarlar > Uygulamalar > KaraKutu.

| Ne | Nerede |
|---|---|
| Program | `C:\Program Files\KaraKutu` |
| Kayıtlar (7 gün) ve kapanma raporları | `C:\ProgramData\KaraKutu` |
| Elle çıkarılan raporlar | `Belgeler\KaraKutu` |

## Derleme

MinGW-w64 gerekir.

- Windows: `derle.bat`
- Linux: `./derle.sh`

`test/` klasöründe, gerçek donanım olmadan denemek için sahte NVML, HWiNFO ve Afterburner kaynakları var.

## Sınırlar

- Saniyede bir ölçer, milisaniyelik voltaj çökmesini göremez. 12V'un normal görünmesi güç kaynağını aklamaz.
- Ekran kartı ölçümleri yalnızca NVIDIA'da çalışır.
- Afterburner'dan gelen değerler oturum açılana kadar boş kalır.
- HWiNFO'nun ücretsiz sürümü paylaşılan belleği 12 saatte bir kapatır.
- Arızayı çözmez, kanıt toplar.

## Kaynaklar

- Super I/O yazmaç adresleri: Linux çekirdeği, `drivers/hwmon/nct6775`
- Voltaj bölücü oranları: LibreHardwareMonitor
