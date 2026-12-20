# Firebase setup (one time)

The device and the app talk only through a Firebase Realtime Database. The free Spark
plan is enough. Why Firebase: [DESIGN.md section 2](../DESIGN.md#2-system-overview).

Sign-in methods:

- **The device** always uses an **email/password** account. A microcontroller can't show
  a Google sign-in screen.
- **You, in the app,** can use **Google** or **email/password**. Google is optional (section
  below). Email/password works with no extra setup.

Whatever the method, an account can only see the door after its UID is added under
`/allowedUsers` (step 7).

## Basic setup

1. **Create a project** at <https://console.firebase.google.com>. Google Analytics isn't needed.
2. **Authentication → Sign-in method:** enable **Email/Password**.
3. **Authentication → Users → Add user:** create the device's account (for example
   `door-sensor@yourdomain`, long random password). If you'll sign in to the app with
   email/password too, add an account for yourself as well. Note each **User UID**.
4. **Authentication → Settings → User actions:** untick **Enable create (sign-up)**, so nobody
   else can create an account with the project's public API key. This also blocks your
   *first* Google sign-in. See [Letting a new account in](#letting-a-new-account-in).
5. **Realtime Database → Create database.** Pick a location and start in **locked mode**.
6. **Realtime Database → Rules:** paste [database.rules.json](database.rules.json) and publish.
7. **Realtime Database → Data:** add the UIDs that may use the system:

   ```
   allowedUsers
     <device UID>: true
     <your UID>:   true
   ```

   The rules make `/allowedUsers` unreadable and unwritable to clients, so only the console
   can change it.
8. **Project settings → General → Your project:** copy the **Web API Key**. It starts with
   `AIza` and is 39 characters long. If the page says "No Web API Key for this project",
   Authentication isn't enabled yet (step 2). With the database URL (shown at the top of
   the Data tab) and the device account, it goes into `firmware/include/secrets.h` (see
   `secrets.example.h`). You don't need to add a Firebase "app" for the device. The
   Android/iOS apps for the phone are registered by `flutterfire configure` (step 10).
9. If you want Google sign-in, enable it now (step 1 below), **before** running
   `flutterfire configure`. That command copies the OAuth client IDs into the app's config.
   If you enable it later, run the command again.
10. Set up the app: [app/README.md](../app/README.md).

## Google sign-in

Works on Android and iOS. No paid account needed.

1. **Authentication → Sign-in method → Add new provider → Google:** enable it, choose a
   support email and save. This creates the OAuth clients the app needs.
2. **Android: register your signing key's fingerprint.** Google only accepts sign-ins from
   builds signed with a key it knows. Get the SHA-1 and SHA-256 of the debug key:

   ```sh
   # Windows (PowerShell)
   keytool -list -v -alias androiddebugkey -storepass android -keypass android `
     -keystore "$env:USERPROFILE\.android\debug.keystore"
   # macOS / Linux
   keytool -list -v -alias androiddebugkey -storepass android -keypass android \
     -keystore ~/.android/debug.keystore
   ```

   (`cd app/android && ./gradlew signingReport` prints the same.) Add both fingerprints under
   **Project settings → General → Your apps → (Android app) → Add fingerprint**, or with the
   CLI: `firebase apps:android:sha:create <android app id> <sha without colons>`. Do the same
   later for your release key, and for the Play App Signing key if you publish through
   Google Play. The debug key on the original dev machine is already registered.
3. **Re-run `flutterfire configure`** in `app/`. This refreshes `google-services.json`, which
   must contain the web OAuth client (`client_type: 3`), and fills in `iosClientId` in
   `firebase_options.dart`.
4. **iOS: add the URL scheme** Google uses to return to the app. This is already done for the
   `door-lock-tracking` project. It's the `iosClientId` from `firebase_options.dart`, written
   in reverse (`REVERSED_CLIENT_ID` in `GoogleService-Info.plist`), in `app/ios/Runner/Info.plist`:

   ```xml
   <key>CFBundleURLTypes</key>
   <array>
     <dict>
       <key>CFBundleTypeRole</key>
       <string>Editor</string>
       <key>CFBundleURLSchemes</key>
       <array>
         <string>com.googleusercontent.apps.1234567890-abcdef</string> <!-- your REVERSED_CLIENT_ID -->
       </array>
     </dict>
   </array>
   ```

   In Xcode, this is **Runner target → Info → URL Types → +**. The app passes the iOS client ID
   from `firebase_options.dart`, so `GIDClientID` in `Info.plist` isn't needed.

If Google sign-in on Android closes without signing in, or reports
`clientConfigurationError`, the cause is almost always a missing or wrong SHA fingerprint or
package name (step 2). Fix it, then re-download the config (step 3).

## Letting a new account in

A Google account gets its Firebase UID the first time it signs in. Two hurdles:

1. **Sign-up is disabled** (basic step 4), so the first sign-in fails with "New accounts are
   disabled". Temporarily tick **Enable create (sign-up)**, sign in once in the app, then
   untick it again. Later sign-ins with that account work with sign-up disabled.
2. **The UID isn't allowed yet**, so the app shows "Could not read the database" along with
   the account's **UID** and a **Copy UID** button. Add it under `/allowedUsers` (basic step 7)
   and tap Retry.

Leaving sign-up enabled permanently would also work: the allow-list still blocks everyone
else from reading or writing data. It would, however, let strangers create (empty) accounts in your
project.

Firebase's default is one account per email address. If you first signed in with
email/password and later use Google with the same address, Firebase may merge or replace
the sign-in method on that account. Either way, the UID the app shows is the one to
allow-list.

## Data layout

See [DESIGN.md section 6](../DESIGN.md#6-database-contract).
