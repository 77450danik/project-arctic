# Диспетчер пристроїв

`devmgmt.exe` (`runtime/wine/modules/programs/devmgmt`) — власна програма
Arctic у вигляді Windows 11. ReactOS-овий диспетчер (devmgr.dll, MMC-подібне
вікно) більше не показується: `DeviceManager_Execute` у devmgr.dll запускає
devmgmt.exe (патч ReactOS 0131), як Windows запускає `devmgmt.msc`.

Звідки відкривається: `devmgmt.msc` і `devmgmt.exe` (App Paths у
`runtime/registry/devmgmt.reg`), панель керування (пункт
`{74246bfc-4c96-11d0-abef-0020af6b0b7a}`, Microsoft.DeviceManager),
«Адміністрування» (ярлик з `ci/build-rootfs.sh`), сторінки «Звук», «Мережа» і
sysdm через devmgr.dll.

## Вигляд

- командна панель як у провіднику: «Сканувати», «Оновити драйвер»,
  «Вимкнути»/«Увімкнути», «Видалити», «Вигляд» (за типом, за підключенням,
  приховані пристрої), пошук;
- список: комп'ютер, класи, пристрої (або дерево за батьками); стан
  пристрою — кольоровий текст праворуч («Вимкнено», «Немає драйвера»,
  «Помилка (код N)», «Не підключено»);
- праворуч відомості про вибране: клас, стан, виробник, розташування,
  драйвер (постачальник, версія, дата), служба, ID обладнання, шлях до
  екземпляра; правий клік по значенню — «Копіювати»;
- значки класів — setupapi (Win11-icon-theme, `tools/make-class-icons.py`),
  значки команд — малюнки меню оболонки (`tools/devmgmt-icons.py`), значок
  програми — `tools/make-devmgmt-icon.py`.

## Лише публічні API

Програма читає й змінює пристрої тільки через SetupAPI, cfgmgr32 і newdev, як
диспетчер Windows: `SetupDiGetClassDevs`, `CM_Get_DevNode_Status`,
DEVPKEY-властивості, `SetupDiCallClassInstaller` (`DIF_PROPERTYCHANGE`,
`DIF_REMOVE`), `UpdateDriverForPlugAndPlayDevices`, `CM_Reenumerate_DevNode`.
Тому вона керує будь-яким пристроєм під будь-яким драйвером і не залежить від
того, хто стоїть за PnP: теперішній менеджер у winedevice чи майбутній бекенд
драйверів Windows у ядрі.

Без прав адміністратора зміна (`ERROR_ACCESS_DENIED`) повторюється з копії
програми, піднятої через UAC: `devmgmt /enable|/disable|/uninstall "<шлях>"`,
`devmgmt /update "<шлях>" "<inf>"`.

## Що під нею

- setupapi, cfgmgr32 (патч Wine 0164): значки й назви класів, стан
  пристроїв, присутні й фантомні, дерево батьків; системні шини `ROOT\…`
  вимкнути не можна.
- setupapi, ntoskrnl (патч Wine 0165): `SetupDiSetClassInstallParams`,
  `DIF_PROPERTYCHANGE` через `CONFIGFLAG_DISABLED` у ConfigFlags; вимкнений
  пристрій ntoskrnl не запускає. Зміна діє після перезавантаження
  (`DI_NEEDRESTART`), як у Windows для пристрою, який не можна зупинити зараз.

## Ще немає

- PCI, ACPI, процесорів, дисків хоста, аудіокодеків у дереві: їх перелічить
  PnP бекенда драйверів у ядрі; перелічувач у winedevice дублював би його.
- назв USB-пристроїв без драйвера (складені пристрої, їхні інтерфейси):
  потрібні INF загальних класів USB (`USB\COMPOSITE`, `USB\Class_08`…) без
  служби — назва й клас, драйвер не захоплюється;
- зупинки пристрою наживо (лише після перезавантаження);
- `CM_Reenumerate_DevNode` у cfgmgr32 — заглушка: «Сканувати» перечитує
  список.
