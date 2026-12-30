# macOS release updates

Local source installs update in place with a local Keychain signing identity; public macOS releases require Developer ID signing, Apple notarization, and Sparkle 2.

## Local installation and release status

`meson install -C build --no-rebuild --skip-subprojects` (or `make install`) updates a local source build while reusing a local signing certificate to preserve the application identity ([Build and install](build.md#macos-updates)).

**Release status (commit `0dcf8ec`, 2026-12-11):** `wsap_term` does not include a network update client. The packaging script signs packages when `MACOS_SIGN_IDENTITY` is set, but does not notarize packages or publish an update feed. The application bundle identifier is `org.wsap.wsap-term`, and both bundle version fields take the Meson project version.

## Release updater

Use [Sparkle 2](https://sparkle-project.org/documentation/) for public macOS updates rather than writing a custom update downloader, and keep the updater disabled in local source builds. Enabling automatic public updates requires these steps:

1. Sign each release with a Developer ID Application identity from the same Apple team.
2. Keep the bundle identifier unchanged.
3. Enable the hardened runtime with only the required terminal entitlements.
4. Sign nested binaries and frameworks before signing the application bundle.
5. Notarize the release with Apple and staple the ticket.
6. Increment `CFBundleVersion` for each new release.
7. Set `CFBundleShortVersionString` to the release version.
8. Publish the appcast feed and update archives over HTTPS.
9. Embed the Sparkle EdDSA public key in the application bundle.
10. Sign each update archive with the matching EdDSA private key.
11. Store signing keys outside the repository and build logs.

This repository does not configure an appcast URL, Developer ID, or update keys. Do not enable the updater with test keys or an unverified download server. A local self-signed certificate is invalid for public distribution, and switching from a local certificate to a Developer ID can require re-granting macOS system permissions.

## Terminal session safety

Check for updates without replacing the running executable binary. Present an explicit install-and-restart prompt, warn before closing active terminal sessions, and allow postponing the update. Let Sparkle verify and replace the complete bundle; never modify files inside a running signed application bundle.

Test updates from a prior release before publication: verify signature errors, interrupted downloads, canceled restarts, and folder-access permissions after restart. Test both Apple Silicon and Intel packages when publishing both architectures.

## References

- [Apple: Code signing requirements](https://developer.apple.com/documentation/technotes/tn3127-inside-code-signing-requirements)
- [Apple: Code signing in depth](https://developer.apple.com/library/archive/technotes/tn2206/_index.html)
- [Apple: Notarizing macOS software](https://developer.apple.com/documentation/security/notarizing-macos-software-before-distribution)
- [Sparkle: Security and reliability](https://sparkle-project.org/documentation/security-and-reliability/)
