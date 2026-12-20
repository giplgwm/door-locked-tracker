# Building the iOS app and installing it on an iPhone

This guide covers building the Flutter app in [app/](app/) on a Mac and installing it on an
iPhone over a cable. For Firebase setup, see [firebase/README.md](firebase/README.md). For
app details, see [app/README.md](app/README.md).

> **Important:** `app/lib/firebase_options.dart` is generated on each machine and is not
> committed. The app won't compile until you create it in [step 3](#3-link-the-app-to-firebase).

## 1. Install the tools (one time)

- **Xcode** from the Mac App Store. Open it once so it installs its extra components, then run:

  ```sh
  sudo xcodebuild -runFirstLaunch
  ```

- **Flutter** 3.44 or newer (tested with 3.50.3):
  <https://docs.flutter.dev/get-started/install/macos>. Then run `flutter doctor` and fix
  anything it reports in the iOS section.
- **CocoaPods**. Some Firebase plugins may still need it:

  ```sh
  brew install cocoapods
  ```

- **Node.js**, which the Firebase CLI needs: `brew install node`.

## 2. Clone the repo and get the packages

```sh
git clone https://github.com/giplgwm/door-locked-tracker.git
cd door-locked-tracker/app
flutter pub get
```

## 3. Link the app to Firebase

```sh
npm install -g firebase-tools
firebase login
dart pub global activate flutterfire_cli
flutterfire configure --project=door-lock-tracking --platforms=android,ios \
  --android-package-name=com.giplgwm.door_lock --ios-bundle-id=com.giplgwm.doorLock
```

- Sign in with a Google account that has access to the `door-lock-tracking` Firebase project.
- This writes `lib/firebase_options.dart` and `ios/Runner/GoogleService-Info.plist`. Both
  are git-ignored.
- If the shell can't find `flutterfire`, add the Dart tools folder to your PATH:

  ```sh
  echo 'export PATH="$PATH:$HOME/.pub-cache/bin"' >> ~/.zshrc && source ~/.zshrc
  ```

## 4. Set up code signing in Xcode

1. Open the workspace. Use the `.xcworkspace`, not the `.xcodeproj`:

   ```sh
   open ios/Runner.xcworkspace
   ```

2. In **Xcode → Settings → Accounts**, add your Apple ID if it isn't already there.
3. Select the **Runner** target, then **Signing & Capabilities**:
   - Tick **Automatically manage signing**.
   - Choose your Apple ID as the **Team**.

### If the bundle ID is taken

Xcode may say `com.giplgwm.doorLock` isn't available. That happens when a different Apple
ID has already registered it. To fix it:

1. Change **Bundle Identifier** to something unique, such as `com.yourname.doorLock`.
2. Run `flutterfire configure` again (step 3) with `--ios-bundle-id=<your new ID>`.
3. If you use Google sign-in, replace the URL scheme in `ios/Runner/Info.plist` with the new
   reversed `iosClientId`. See [firebase/README.md](firebase/README.md#google-sign-in).

## 5. Prepare the iPhone

1. Connect the iPhone to the Mac with a cable, unlock it, and tap **Trust**.
2. Turn on **Settings → Privacy & Security → Developer Mode**. The phone restarts. After it
   comes back, confirm that you want to turn it on.

## 6. Build and install

```sh
flutter devices                       # find your iPhone's device ID
flutter run --release -d <device-id>
```

- Use `--release`. A debug build won't launch from the home screen once the phone is
  unplugged from the Mac.
- The first build takes several minutes.

## 7. Trust the developer on the iPhone

If iOS shows "Untrusted Developer" the first time you open the app, go to
**Settings → General → VPN & Device Management**, tap your Apple ID, and choose **Trust**.

## 8. Sign in and calibrate

1. Sign in with Google, or with an email/password account created in the Firebase console.
2. The account's UID must be listed under `/allowedUsers`. If it isn't, the app shows the
   UID with a **Copy UID** button. Add it in the Firebase console
   ([firebase/README.md](firebase/README.md#letting-a-new-account-in)), then tap **Retry**.
3. Tap the tune icon to calibrate (see [app/README.md](app/README.md#screens)).

## Apple account limits

| Account | What you get |
|---------|--------------|
| Free Apple ID | Installs on your own devices. The app stops opening after **7 days**. To re-sign it, plug the phone in and run step 6 again. |
| Apple Developer Program ($99/year) | Builds stay valid for a year. You can share the app with other people's iPhones through **TestFlight**, with no cable needed. |

## Troubleshooting

- **`firebase_options.dart` not found:** step 3 hasn't been run on this machine.
- **No signing certificate / no team selected:** finish step 4 in Xcode.
- **iPhone not listed in `flutter devices`:** unlock the phone, tap Trust, and make sure
  Developer Mode is on. Also try opening Xcode → Window → Devices and Simulators once.
- **CocoaPods errors:** run `cd ios && pod install --repo-update && cd ..`, then build again.
- **Google sign-in returns without signing in:** the URL scheme in `ios/Runner/Info.plist`
  doesn't match this Firebase project's reversed `iosClientId`.

## Optional: let Claude Code do it

[Claude Code](https://code.claude.com/docs/en/overview) can run most of these steps for you.
Install it, then start it in the app folder:

```sh
curl -fsSL https://claude.ai/install.sh | bash
cd door-locked-tracker/app
claude
```

Then ask it to follow this guide. You still have to do these yourself:

- install Xcode
- sign in to Firebase in the browser
- pick the team in Xcode
- tap the confirmations on the iPhone
