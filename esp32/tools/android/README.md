# Trypillia Drive for Android

Shows the files of an ESP32 running the Trypillia FS1 firmware as a storage location on Android, the same way `../drive` shows them on Linux and Windows. The board appears in the system file manager, in Total Commander and in any app that uses the system file picker.

## How it works

```
Total Commander / Files / any picker
        │  content:// (Storage Access Framework)
        ▼
TrypilliaProvider (DocumentsProvider)      app/src/main/java/.../TrypilliaProvider.kt
        │
        ▼
Board ── UsbPort (usb-serial-for-android)  USB OTG, CH340 1a86:7523, 115200 8N1
        │
        ▼
bridge (gomobile) ── ../fs1                shared FS1 protocol client, also used by ../drive
```

- `../fs1` is pure Go and holds the FS1 protocol: framing, name encoding, chunked reads and writes. The desktop drive and this app both use it, so a protocol change lands in one place.
- `bridge/` wraps `fs1` for gomobile. The Kotlin side only supplies a `Port` that reads and writes bytes over USB.
- The provider hides its root while no board is connected and shows it again after the handshake succeeds.
- Documents are opened with `StorageManager.openProxyFileDescriptor`, so callers can seek, which large copies and editors need.

## Limits

- The firmware has one flat directory, so folders cannot be created.
- File names are at most 30 UTF-8 bytes. Longer names are shortened when a new file is created through the provider.
- Apps that only understand plain paths such as `/sdcard/...` cannot see the board. Android has no way to mount it there without root.
- One app can own the USB port at a time.

## Use

1. Install the APK and plug the board in with an OTG cable.
2. Accept the USB prompt. The app connects after the Trypillia handshake. It has no launcher icon or screen: like the FUSE drive on desktop, it works in the background and only exposes the storage location.
3. In Total Commander add the location through the system storage picker and choose **Trypillia**. The Files app lists it in its side menu.

## Build

Requirements: JDK 17, Android SDK 35 with an NDK, Go 1.26 or newer and Gradle 8.10 or newer.

```sh
go install golang.org/x/mobile/cmd/gomobile@latest
go install golang.org/x/mobile/cmd/gobind@latest
gomobile init

cd bridge
go get golang.org/x/mobile/bind@latest
gomobile bind -target=android -androidapi 26 -javapkg org.trypillia -o ../app/libs/trypillia.aar .
cd ..

gradle :app:assembleDebug
```

The generated Java package is `org.trypillia.drive`. The AAR is not committed.
