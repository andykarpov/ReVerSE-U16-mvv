# VNC2: сборка и прошивка под Linux

Инструменты для прошивки USB-контроллера VNC2 (FTDI Vinculum-II) на ReVerSE-U16
без Windows и без `wine32:i386`/multiarch.

## Сборка

```
u16_vnc2/tools/vnc2-toolchain-setup.sh      # один раз
u16_vnc2/tools/vnc2-build.sh -l stdio.a -o fw.rom u16_tsconf/vnc2/u16_vnc2_firmware_build.c
u16_vnc2/tools/vnc2-build.sh -o nextzx.rom u16_nextzx/vnc2/ReverseU16_VNC2.c
```

`vnc2-toolchain-setup.sh` кладёт всё в `~/.local/share/vnc2-toolchain` (около 1.6 ГБ,
удаляется через `rm -rf`), в систему ничего не ставит:

* портативный Wine (сборка Kron4ek, вариант `wow64`): запускает 32-битные exe без
  32-битных системных библиотек;
* FTDI Vinculum II Toolchain V2.0.2-SP2: копия с ftdichip.com из Internet Archive,
  распакованная через 7z (SHA-256 закреплён в скрипте).

Используются только консольные `VinC`/`VinCpp`/`VinAsm`/`VinL`; IDE не нужна.
Опции `vnc2-build.sh`: `-d` даёт отладочную сборку (`_VDEBUG`, текстовый вывод в UART),
`-l lib.a` добавляет библиотеку.

Проверено: `u16_nextzx/vnc2/ReverseU16_VNC2.c` собирается в ROM, побайтно совпадающий с
`u16_nextzx/vnc2/build/release/ReverseU16_VNC2.rom` (кроме 5 байт метки времени сборки).
Для `u16_tsconf` код совпадает с `Release/firmware.zip`, а хвост последней библиотеки
короче на 620 байт: оригинал 2016 года, видимо, собирали другим патчем toolchain.

## Прошивка: `vnc2prog.py` (UART ProgLoader)

```
pip install --user pyserial
u16_vnc2/tools/vnc2prog.py -p /dev/ttyUSB0 check
u16_vnc2/tools/vnc2prog.py -p /dev/ttyUSB0 read backup.bin            # дамп флеша, 256 КБ
u16_vnc2/tools/vnc2prog.py -p /dev/ttyUSB0 write fw.rom                # запись и проверка
u16_vnc2/tools/vnc2prog.py -p /dev/ttyUSB0 -b 1000000 write fw.zip     # .zip с одним .rom тоже подходит
```

Подходит любой USB-UART на 3.3 В. Протокол восстановлен из FTDI FT_Prog v2.8.2.0
(декомпиляция .NET, метод `programVII`) и описан в шапке скрипта.

ProgLoader (FTDI AN_156) лежит в защищённых первых 15 страницах флеша, стереть его нельзя:
неудачная прошивка всегда исправляется повторной.

Подключение (VNC2, корпус 32 вывода):

| VNC2 | вывод | USB-UART |
|---|---|---|
| TXD | 23 | RXD |
| RXD | 24 | TXD |
| RTS# | 25 | CTS (если не подключено, `--no-rtscts`) |
| CTS# | 26 | RTS (если не подключено, `--no-rtscts`) |
| PROG# | 9 | на U16 выведен на разъём X3 |
| RESET# | 10 | на U16 выведен на разъём X3 |
| GND | | GND |

Вход в ProgLoader: держать PROG# в низком уровне и снять RESET#. По умолчанию
скрипт просит сделать это вручную. С `--reset dtr-rts --no-rtscts` он сам дёргает
DTR# → RESET# и RTS# → PROG#.

На U16 линии TXD/RXD/PROG#/RESET# VNC2 заведены ещё и в FPGA: ядро, загруженное
во время прошивки, не должно на них ничего выводить.
