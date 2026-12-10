# Licensing and activation

`Cell::Licensing` (`#include <cell/licensing.hpp>`) checks signed license
files offline, binds licenses to machines through online activation, and
remembers the latest time it has seen so that winding the clock back is
noticed. Vendors issue licenses with the desktop `cell-license` tool.
Ed25519 and SHA-512 are implemented in portable C++
(`src/licensing`), written from RFC 8032 and FIPS 180-4.

## How it works
1. **Generate the key pair, once.** The secret key stays with you, on your
   machine or license server. The product embeds only the public key.
   ```sh
   cell-license keygen vendor.key        # prints the public key as C++ to paste in
   ```
2. **Issue licenses.**
   ```sh
   cell-license issue vendor.key --product com.example.synth --licensee "Ada Lovelace" \
       --edition pro --feature surround --expires 2027-06-30
   ```
   This prints a token, `CELL1.<fields>.<signature>`, that you send to the
   customer. Editing any field (product, edition, expiry, machine)
   invalidates it.
3. **Check it in the product, on the main thread.** The product saves the
   pasted token, then checks it:
   ```cpp
   cell::licensing::Store store("Example Audio", "com.example.synth");
   store.save(pastedToken);
   auto result = store.check(vendorKey);
   if (!result.valid()) showActivation(cell::licensing::describe(result.status));
   else if (result.license.allows("surround")) enableSurround();
   ```
   Pass the outcome to the audio thread through an atomic.

**Machine-bound licenses (online activation):**
- The product sends `ActivationRequest{product, key, machineId(product),
  version}.json()` to your server with its own HTTP client.
- The server checks the key against its records (seats, refunds), then
  answers with `activate(request, license, secretKey)`: a token bound to
  that machine.
- The product saves it. The same token fails with `wrongMachine`
  elsewhere.
- `machineId` is derived by hashing the OS machine identifier with the
  product's id: `/etc/machine-id`, the macOS host UUID, or Windows'
  MachineGuid. It is stable, differs per product, and does not expose the
  raw identifier. If no platform identity is available, including on iOS
  and Android, `machineId` returns an empty string. Mobile applications
  can verify unbound tokens or supply an application-managed identifier
  in `VerifyOptions::machine`.

**Statuses:** `valid`, `missing`, `malformed`, `badSignature`,
`wrongProduct`, `notYetValid`, `expired`, `wrongMachine` and
`clockMovedBack`, each with a `describe()` text. There is a day of
tolerance for clock skew.

**The license file:**
- Location: the user's settings folder (`~/.config/<vendor>` on Linux,
  `~/Library/Application Support/<vendor>` on macOS, `%APPDATA%\<vendor>`
  on Windows), or a folder you choose.
- It holds the token and the latest time seen, and is replaced atomically.

## What it protects, and what it doesn't
- **Signatures stop key generators.** Without the secret key nobody can
  make a license that verifies, and an altered license fails.
- **Nothing on the customer's machine stops a determined cracker.** Someone
  can patch the binary to skip the check, as with every client-side scheme.
  Keep the secret key off products and out of source control. If you need
  more, check in several places, at different times, and off the audio
  thread.
- **The clock check deters casual trial extension.** It does not stop
  someone who deletes the license file.
- **Trials:** issue a short `--expires` license, from your website or on
  first activation.

## Validation (`cell_licensing`)
- **SHA-512:** the empty string, "abc" and a million "a"s match Python's
  `hashlib`.
- **Ed25519:** RFC 8032 test 1 matches. Signatures from OpenSSL 3.0.13 match
  byte for byte, for messages of 1 to 10,000 bytes: four are embedded in the
  test, and 23 were checked while developing. Changed signatures are
  rejected.
- **Licenses:**
  - Issue and verify.
  - An edited payload, another vendor's key, another product, malformed
    tokens, a license from the future, the end of a trial, and a clock set
    back five days are each refused with the right status.
  - Verification takes about 1 ms.
- **Activation:** the request JSON round-trips, and a machine-bound token is
  valid on its machine and refused on another.
- **Store:** save, read back, check, notice a clock wound back three days,
  recover, and remove.
