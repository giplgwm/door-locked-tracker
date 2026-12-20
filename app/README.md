# Door lock app (Flutter, iOS + Android)

Shows whether the door is locked, from anywhere, and runs the calibration that tells the
device what "locked" and "unlocked" look like. It talks only to the Firebase Realtime Database.
The device writes its state there and reads its calibration from there. See
[DESIGN.md](../DESIGN.md) for why.

The app ID is `com.giplgwm.door_lock` on Android and `com.giplgwm.doorLock` on iOS. The
`android/` and `ios/` folders are committed. They hold real setup: the Google Services
Gradle plugin, and the iOS URL scheme for Google sign-in. The Firebase config files are
generated per machine and git-ignored.

## First-time setup

Prerequisites: the Firebase project from [firebase/README.md](../firebase/README.md), with
the Google provider enabled if you want it (enable it before running
`flutterfire configure` below), and [Flutter](https://docs.flutter.dev/get-started/install)
3.44 or newer (tested with 3.50.3). For Android you also need the Android SDK (Android
Studio). For iOS you need a Mac with Xcode.

```sh
cd app
flutter pub get

# Firebase CLI + FlutterFire CLI, then link the app to your project.
npm install -g firebase-tools
firebase login
dart pub global activate flutterfire_cli
flutterfire configure --project=door-lock-tracking --platforms=android,ios \
  --android-package-name=com.giplgwm.door_lock --ios-bundle-id=com.giplgwm.doorLock
```

`flutterfire configure` writes `lib/firebase_options.dart` and
`android/app/google-services.json`, and on a Mac also `ios/Runner/GoogleService-Info.plist`.
On Windows it skips the iOS plist, which the app doesn't need: Firebase starts from
`firebase_options.dart`. Run the command again after enabling a new sign-in provider or
adding SHA fingerprints, so the files pick up the new OAuth clients.

For Google sign-in on Android, register your signing key's SHA fingerprints (see
[firebase/README.md](../firebase/README.md#google-sign-in)). The iOS URL scheme is already in
`ios/Runner/Info.plist` for this Firebase project. If you use a different Firebase project,
replace it with your reversed `iosClientId`.

### Windows: Android NDK

If the build fails with `Android sdkmanager did not install NDK 28.2.13676358`, install the NDK
yourself. Recent SDK command-line tools replaced `sdkmanager` with the `android` CLI, which
Gradle's automatic install doesn't handle yet:

```powershell
$sdk = "$env:LOCALAPPDATA\Android\sdk"
& "$sdk\cmdline-tools\latest\bin\android.exe" --sdk="$sdk" sdk install ndk/28.2.13676358
```

On the original dev machine, Flutter is installed at `C:\Users\josh\develop\flutter` and
isn't on PATH. Add `C:\Users\josh\develop\flutter\bin` to PATH, or call `flutter.bat` by its full path.

## Run

```sh
flutter run                # on a connected phone or emulator
flutter build apk --debug  # build/app/outputs/flutter-apk/app-debug.apk
```

iOS: open `ios/Runner.xcworkspace` in Xcode once and choose your team under Signing &
Capabilities. A free Apple ID can install to your own iPhone, but the app must be re-signed
every 7 days. The paid Apple Developer Program removes that limit and allows TestFlight.

## Screens

- **Sign in:** with Google, or an email/password account from the Firebase console.
  A new account must be allow-listed first. If it isn't, the status screen shows its UID with
  a copy button ([firebase/README.md](../firebase/README.md#letting-a-new-account-in)).
- **Front door:** locked / unlocked / unknown / not calibrated / sensor error, the time it
  changed, and a warning if the device hasn't checked in for 15 minutes.
- **Calibrate** (tune icon): opens a live view of the sensor. Turn the lock to unlocked
  and tap Capture, then do the same for locked, then Save to device. Each capture averages
  2 s of readings. The trash icon clears the calibration. The device sends live readings
  for about 45 s after the screen opens or the lock state changes; after that, tap the
  refresh icon (at most 3 times a minute) to get more. The device stops sending after
  5 minutes in a row and then ignores refreshes for 15 minutes, so capture promptly.
  The live view says when the sensor overflows (field beyond its range). Overflow at the
  locked position is fine: if the unlocked capture stayed in range, the device counts
  overflow as locked. If the unlocked capture overflowed, the screen asks you to move the
  magnet or sensor apart and recapture.
  Below that, **Detection thresholds** sets where locked and unlocked start, as a percentage
  of the way from the saved unlocked reading to the saved locked one (defaults: locked above
  30%, unlocked below 15%). It shows where the live reading sits, so you can lock and unlock
  a few times and check it lands clearly past each cutoff. "Use defaults" removes the saved
  values.
