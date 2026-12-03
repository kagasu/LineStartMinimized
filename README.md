# LineStartMinimized

Small launcher that starts PC LINE at logon and auto-closes its main window, leaving it in the system tray.

## Usage

Copy `Launcher.exe` to your Startup folder:

```
copy x64\Release\Launcher.exe "%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\"
```

Turn off LINE's own "Run at Windows startup" option.

### Uninstall

```
del "%APPDATA%\Microsoft\Windows\Start Menu\Programs\Startup\Launcher.exe"
```

## License

MIT License (see LICENSE)
