import 'dart:io' show Platform;

import 'package:firebase_auth/firebase_auth.dart';
import 'package:google_sign_in/google_sign_in.dart';

import 'firebase_options.dart';

/// Thrown when the user backs out of a sign-in sheet. Callers should ignore it silently.
class SignInCanceled implements Exception {}

Future<void>? _googleInit;

Future<void> _ensureGoogleInitialized() {
  // Android reads the web client ID from google-services.json. iOS needs its own client ID,
  // which `flutterfire configure` puts in firebase_options.dart once Google sign-in is
  // enabled in the console. If it's null, the plugin falls back to GIDClientID in Info.plist.
  return _googleInit ??= GoogleSignIn.instance
      .initialize(clientId: Platform.isIOS ? DefaultFirebaseOptions.currentPlatform.iosClientId : null)
      .catchError((Object e) {
    _googleInit = null; // allow a retry after fixing the configuration
    throw e;
  });
}

Future<void> signInWithGoogle() async {
  await _ensureGoogleInitialized();
  final GoogleSignInAccount account;
  try {
    account = await GoogleSignIn.instance.authenticate();
  } on GoogleSignInException catch (e) {
    if (e.code == GoogleSignInExceptionCode.canceled) throw SignInCanceled();
    rethrow;
  }
  final credential = GoogleAuthProvider.credential(idToken: account.authentication.idToken);
  await FirebaseAuth.instance.signInWithCredential(credential);
}

Future<void> signInWithEmail(String email, String password) =>
    FirebaseAuth.instance.signInWithEmailAndPassword(email: email, password: password);

Future<void> signOut() async {
  // Also clear Google's cached account so the next sign-in offers the account picker.
  if (_googleInit != null) {
    try {
      await GoogleSignIn.instance.signOut();
    } catch (_) {}
  }
  await FirebaseAuth.instance.signOut();
}

/// A readable message for a failed sign-in.
String describeAuthError(Object e) => switch (e) {
      FirebaseAuthException(code: 'admin-restricted-operation') =>
        'New accounts are disabled for this project. Turn on "Enable create (sign-up)" in the '
            'Firebase console, sign in once, then turn it off again (see firebase/README.md).',
      FirebaseAuthException(code: 'account-exists-with-different-credential') =>
        'An account with this email already exists with a different sign-in method. '
            'Sign in with that method instead.',
      FirebaseAuthException(:final message, :final code) => message ?? code,
      GoogleSignInException(:final code, :final description) =>
        'Google sign-in failed ($code)${description != null ? ': $description' : ''}',
      _ => e.toString(),
    };
