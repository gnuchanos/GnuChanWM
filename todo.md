# GnuChanWM gelistirme listesi

Openbox kaynak incelemesi ile `src/` kaynaklarinin karsilastirmasindan olusturuldu. Hedef Openbox'in tum urun davranisini kopyalamak degil; X11/ICCCM/EWMH sozlesmelerini dogru uygulamak ve uygulama input'unu WM'den bagimsiz tutmaktir.

**Durum ayrimi:** Bu dosyanin ust bolumundeki kutular kod/ozellik islerinin durumunu gosterir. Test yazma ve test calistirma durumu yalnizca en alttaki **Testler ve kabul** bolumundedir.

## Ana isler — kod ve ozellikler

### P0 — Temel input yolu

- [x] Client'in secmedigi button olaylarini client/root propagation zincirinde WM masaustu tiklamasina donusturmeden uygulamaya birak.
- [x] Alt+Button1 tasima ve Alt+Button3 resize grab'lerini client input'unun ustune kur.
- [x] Frame, client ve client child window olaylarini ayni managed client'a cozumle.
- [x] Override-redirect popup pencerelerini normal frame yonetiminden muaf tut.

### P1 — X11 pencere yasam dongusu ve geometri

- [x] `wm_manage.c::manage_configure()` icinde client x/y ve border-width isteklerini frame geometrisinden ayir; sibling ve stack mode isteklerini frame'lere uygula.
- [x] ICCCM min/max/base/increment/aspect ipuclarini client resize, WM resize ve maximize geometrisinde ortak boyut seciciyle uygula.
- [x] `PWinGravity` ve StaticGravity referansini istemci resize ve frame border degisimlerinde koru.
- [x] Baslangic konumunda `USPosition`/`PPosition` hint'lerini kullan; hint yoksa transient parent veya pointer monitorune gore placement yap ve workarea'ya sigdir.
- [x] Synthetic `ConfigureNotify` olayini root-relative client koordinati, border ve dogru ICCCM alanlariyla gonder; gercek server configure olayini ayri ele al.
- [x] Create/destroy, map/unmap, reparent ve WM restart sirasinda beklenen unmap sayisini client window ID bazinda takip et.
- [x] WM baslangicinda mevcut map edilmis normal child pencerelerini yonet; override-redirect, InputOnly ve unmapped pencereleri atla.
- [x] Unmanage/WM shutdown sirasinda `_NET_FRAME_EXTENTS`, `_NET_WM_DESKTOP`, `WM_STATE`, passive grab ve save-set durumunu temizle; client'i root koordinatinda birak.

### P1 — Odak ve pencere iliskileri

- [x] `focus-follows-mouse` ve `click-to-focus` politikalari icin config secenegi sagla.
- [x] Aktivasyon, workspace restore, transient cozumu, raise, `WM_HINTS InputHint`, `WM_TAKE_FOCUS`, `_NET_ACTIVE_WINDOW` ve focus history islemlerini ortak focus API'sinden yurut.
- [x] `WM_PROTOCOLS` listesini focus ve close istegi aninda yeniden oku.
- [x] `WM_TRANSIENT_FOR` workspace, stacking, minimize/restore, unmanage ve modal davranisini transient aile genelinde uygula.
- [x] `XUrgencyHint`, `WindowGroupHint` ve `WM_CLIENT_LEADER` bilgilerini oku; urgency durumunu EWMH ile esle.
- [ ] `WM_HINTS` icon bilgilerini ve WM_HINTS degisimlerinin tum etkilerini tamamla.
- [x] Override-redirect, dock, splash, desktop, notification, tooltip, dialog ve menu turlerine ayri yonetim politikalari uygula.

### P1 — Event mimarisi ve hata ayiklama

- [ ] Broadcast eden `core_dispatch()` yerine event type/window ID tabanli merkezi dispatch tablosu kur.
- [ ] Frame, client, client child, desktop, menu, tray ve support window sahipligini kaydet; event aninda tekrar `XQueryTree` sorgulama.
- [x] X hata raporlamasinda grab/select/attribute isteklerinin hata kodu, request ve resource ID bilgisini ver; kritik grab hatalarini acikca raporla.
- [x] Varsayilan oturumda sessiz kalan, acilabilir debug logu ekle: event/window, crossing bilgisi, button/state, koordinatlar, grab, focus ve configure request.

### P2 — EWMH ve uygulama uyumlulugu

- [ ] `_NET_SUPPORTED` listesini yalnizca gercekten uygulanan atomlarla eslestir.
- [x] `_NET_FRAME_EXTENTS` property'sini yonetilen client'ta yayinla ve unmanage sirasinda sil.
- [x] `_NET_REQUEST_FRAME_EXTENTS` istegine map oncesinde dogru `CARDINAL/32` extents degerleriyle yanit ver.
- [ ] `_NET_WM_MOVERESIZE` ve client kaynakli move/resize taleplerini klavye, pointer ve cancel yonleriyle uygula.
- [x] `_NET_CLOSE_WINDOW`, `WM_CHANGE_STATE`, `_NET_WM_STATE` add/remove/toggle ve `_NET_ACTIVE_WINDOW` mesajlarini isle; activation timestamp/source kontrollerini uygula.
- [x] `_NET_WM_STATE` degistirirken WM'nin yonetmedigi state atomlarini koru; ClientMessage ve PropertyNotify yollarini eslestir.
- [x] `_NET_CLIENT_LIST_STACKING` ve desktop/client list property'lerini stacking/workspace degisikliklerinde guncelle.
- [ ] Yatay/dikey maximize, fullscreen ve restore state'lerini birbirinden bagimsiz uygula; fullscreen chrome davranisini kullanici tercihi yap.

### P2 — Frame, stacking ve ekran duzeni

- [ ] Titlebar, border, resize hit-area ve client icin ayri X child pencereleri kullan.
- [ ] Click-to-raise, always-on-top, transient aile ve workspace gorunurlugunu ortak stacking modelinden yonet.
- [ ] RandR monitor ekleme/cikarma/rotation degisikliklerinde monitor workarea, bar, placement ve maximize alanlarini guncelle.
- [ ] Buyuk istemci pencerelerini size hint ve kullanici politikasina gore sigdir; titlebar erisilebilirligini koru.
- [ ] Resize edge/corner hit-area, cursor ve button routing'i Alt+resize ile uyumlu hale getir.

### P2 — Compositor ve cursor siniri

- [x] Uygulama pencerelerinin normal cizim/input yolunu X server'a birak; WM uygulama pencerelerini compositor icin redirect etmez.
- [x] Pencere scaling su an devre disi; client/Wine penceresine otomatik uygulanmiyor.
- [x] Client/child cursor'larini degistirme; tema cursor'unu root masaustune uygula.

### P3 — Raporlama ve kaynak karsilastirmasi

- [x] `src/tests/collect_debug_report.sh` ile commit/binary kimligi, X server, DPI/scale, Wine, test sonucu ve WM log hata sayilarini gizli icerigi yazmadan raporla.

## Kaynak karsilastirma haritasi

| Alan | Openbox referansi | GnuChanWM inceleme noktasi |
|---|---|---|
| Client event mask ve propagation | `openbox/client.c`: `CLIENT_EVENTMASK`, `CLIENT_NOPROPAGATEMASK`, `client_manage()` | `src/wm_frame.c` |
| Frame ve client X agaci | `openbox/frame.c`: `frame_grab_client()` ve frame elementleri | `src/wm_frame.c` |
| Root koordinatli configure | `openbox/client.c`: `client_reconfigure()` | `src/wm_frame.c::frame_notify_configure()` |
| Frame extents | `openbox/frame.c`: `_NET_FRAME_EXTENTS` | `src/wm_frame.c`, `src/wm_core.c` |
| Mouse grabs/replay | `openbox/mouse.c`, `openbox/grab.c` | `src/wm_frame.c`, `src/wm_frame_interact.c` |
| Event dispatch | `openbox/event.c::event_get_window()` | `src/wm_core.c::core_dispatch()` |
| Startup pencereleri | `openbox/window.c::window_manage_all()` | `src/wm_manage.c::manage_init()` |
| Hints ve transient | `openbox/client.c::client_get_all()` | `src/wm_manage.c`, `src/wm_focus.c`, `src/wm_frame.c` |
| Configure istekleri | `openbox/client.c::client_configure()` | `src/wm_manage.c::manage_configure()` |

## Testler ve kabul — tum test maddeleri burada

### P0 — Input ve Wine kabul matrisi

- [x] Minimal Xlib test istemcisi farkli client/child bolgelerindeki click, pointer koordinati, `ConfigureNotify` ve ButtonPress bilgilerini kaydeder.
- [x] Xvfb test programlari configure/geometry, `_NET_FRAME_EXTENTS` tur-format-sira, unmanage cleanup ve WM lifecycle kontrollerini icerir.
- [ ] Xvfb'de tam WM'yi baslat; client root koordinatini `XTranslateCoordinates` ile olc ve tasima/resize/maximize/restore sonrasi son `ConfigureNotify` ile karsilastir.
- [ ] Client/root button propagation, client'in kendi sectigi click, Alt+sol tasima, Alt+sag resize, modifiersiz input ve grab release davranisini gercek pointer olaylariyla dogrula.
- [ ] Wine client child/widget click koordinatini ve event propagation davranisini dogrula.
- [ ] Override-redirect Wine popup acilis, popup click ve disaridan dismiss davranisini dogrula.
- [ ] Gercek oturumda winecfg, Winefile, setup.exe inputbox ve TLauncher surum secimini dene; cursor, click, popup ve keyboard focus sonucunu kaydet.
- [ ] Ayni hata Openbox'ta yeniden uretildiginde ayni matrisi ayni cozunurluk, scale, Xorg/Xwayland, Wine ve compositor kosullarinda calistir.

### P1 — Geometri ve pencere yasam dongusu testleri

- [x] `test_manage_configure` ICCCM configure, size hints/aspect, sibling/stack, sentetik ve gercek configure, reparent/unmap, startup, focus-policy ve WM shutdown senaryolarini icerir.
- [x] Gravity anchor hesaplari icin center, southeast ve StaticGravity regresyonlari mevcut.
- [x] Transient aile minimize/restore, nested stacking, parent unmanage ve modal shield testleri mevcut; child window'a gercek XTest pointer click'i ekli.
- [ ] Gravity/reparent/WM restart sonrasinda gercek X geometri referansini entegrasyon testinde dogrula.
- [ ] RandR coklu monitor MapRequest ve Openbox placement karsilastirmasini ekle.
- [ ] Reparent/stacking `ConfigureNotify.above` ve WM restart olaylarini test et.
- [ ] Startup destroy/map yarisi ve baska WM'den devir senaryolarini test et.
- [ ] Modal shield pointer olaylarini Xvfb'de calistir ve uygulama child'ina ulasmadigini dogrula.

### P2 — Protokol, stacking, ekran ve compositor testleri

- [x] Bilinmeyen `_NET_WM_STATE` atomlarini koruma, fullscreen/modal PropertyNotify ve ClientMessage esligi testleri mevcut.
- [x] `_NET_CLOSE_WINDOW`, `WM_CHANGE_STATE`, pager activation, stale/untimestamped activation ve gecersiz state action regresyonlari manage testine eklendi.
- [x] `_NET_CLIENT_LIST_STACKING` property'sinin bottom-to-top sira ve unmanaged client dislama regresyonu manage testine eklendi.
- [x] Desktop/dock/splash/notification/tooltip/menu tiplerinin unmanaged, dialog/utility tiplerinin managed olmasini regresyonda dene.
- [x] `_NET_REQUEST_FRAME_EXTENTS` map oncesi `CARDINAL/32` dortlu sira test ediliyor.
- [x] `test_frame_move_redraw` frame redraw davranisini test ediyor.
- [ ] `_NET_SUPPORTED` ilan edilen her atom icin property/message davranisini test et.
- [ ] `_NET_CLIENT_LIST_STACKING`, workspace desktop property ve active window siralamasini pager/taskbar senaryosunda test et.
- [ ] Bagimsiz maximize/fullscreen/restore state gecislerini test et.
- [ ] RandR monitor ekle/cikar/rotation, workarea, bar ve maximize uyumunu test et.
- [ ] Compositor redirect/unredirect, damage, destroy, suspend/resume ve shutdown senaryolarini test et.
- [ ] Resize edge/corner cursor ve routing'i Alt+resize ile karsilastir.

### P3 — Test calistirici ve kabul kosullari

- [x] `src/tests/run_ci.sh` ve GitHub Actions workflow'u eklendi; screenshot config, state, protocol, manage/configure, redraw ve transient testlerini derleyip calistirir.
- [x] Tam Debian kaynak derlemesi `-Wall -Wextra` ile uyarisiz; `git diff --check` temiz.
- [ ] Ubuntu GitHub Actions runner'inda Xvfb testlerinin gectigini dogrula.
- [ ] Geometri/protokol icin X server gerektirmeyen unit testlerini Xvfb entegrasyon testlerinden ayir.
- [ ] Her protokol duzeltmesini ayni istemci matrisiyle Openbox referans davranisina karsi calistir.
- [ ] Wine gercek oturum kabul sonucunu ayri kaydet; Xvfb basarisi Wine uyumlulugu yerine gecmez.

## Bitmis sayilma kosulu

Bir kod maddesi ancak ust bolumde uygulanmis; ona bagli testler ise bu bolumde otomatik gecmis veya gereken gercek oturumda kabul edilmis oldugunda kapanir. Xvfb ve Wine/Openbox kabul testleri tamamlanmadan fare/koordinat sorunu kapali sayilmaz.
