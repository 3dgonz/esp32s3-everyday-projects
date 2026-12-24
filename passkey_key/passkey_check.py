#!/usr/bin/env python3
"""Check an ESP32-S3 running Pico FIDO (or any FIDO2 security key) from a computer.

Does what a website does when you add a passkey and sign in with it, but locally,
with a made-up relying party, so you can test the key before trusting it with a
real account:

  python3 passkey_check.py info                 # what the key reports
  python3 passkey_check.py set-pin              # first time only: set a PIN
  python3 passkey_check.py test                 # register a passkey, sign in, verify
  python3 passkey_check.py test --rounds 20     # ... and time 20 sign-ins
  python3 passkey_check.py list                 # passkeys stored on the key (needs PIN)
  python3 passkey_check.py delete-test          # remove the test passkeys again

The PIN is read from the PASSKEY_PIN environment variable, or asked for.
Needs: pip install fido2==2.2.1
MIT licence, 3DGo 2026. https://3dgo.co.nz/blog/esp32-s3-passkey-security-key-pico-fido/
"""
import argparse
import dataclasses
import getpass
import os
import statistics
import sys
import time

from fido2.client import DefaultClientDataCollector, Fido2Client, UserInteraction
from fido2.ctap2 import Ctap2
from fido2.ctap2.credman import CredentialManagement
from fido2.ctap2.pin import ClientPin
from fido2.hid import CtapHidDevice
from fido2.server import Fido2Server
from fido2.webauthn import (
    PublicKeyCredentialRpEntity,
    PublicKeyCredentialUserEntity,
    ResidentKeyRequirement,
    UserVerificationRequirement,
)

RP_ID = "passkey-test.3dgo.invalid"  # .invalid can never be a real website
ORIGIN = "https://" + RP_ID
USER = PublicKeyCredentialUserEntity(id=b"3dgo-test-user-01", name="test@example.com",
                                     display_name="Passkey test")


def get_pin(confirm=False):
    pin = os.environ.get("PASSKEY_PIN")
    if pin:
        return pin
    pin = getpass.getpass("Security key PIN: ")
    if confirm and getpass.getpass("Again: ") != pin:
        sys.exit("PINs don't match")
    return pin


class Prompt(UserInteraction):
    def prompt_up(self):
        print("  Touch / press the key's button now (if press-to-confirm is on)...")

    def request_pin(self, permissions, rp_id):
        return get_pin()

    def request_uv(self, permissions, rp_id):
        return True


def find_key():
    devs = list(CtapHidDevice.list_devices())
    if not devs:
        sys.exit("No FIDO key found. Is the board plugged in by its USB (native) port?")
    if len(devs) > 1:
        print(f"{len(devs)} keys found, using the first one.")
    return devs[0]


def cmd_info(dev):
    d = dev.descriptor
    print(f"Product   : {d.product_name}  (USB {d.vid:04x}:{d.pid:04x})")
    info = Ctap2(dev).get_info()
    fw = info.firmware_version
    if fw:
        print(f"Firmware  : {fw >> 8}.{fw & 0xff}")
    print(f"Versions  : {', '.join(info.versions)}")
    print(f"AAGUID    : {info.aaguid}")
    print(f"PIN set   : {info.options.get('clientPin')}")
    print(f"Passkeys  : {'yes' if info.options.get('rk') else 'no'} (resident / discoverable credentials)")
    algs = {-7: "ES256 (P-256)", -8: "EdDSA", -35: "ES384", -36: "ES512", -47: "ES256K", -257: "RS256"}
    print(f"Algorithms: {', '.join(algs.get(a['alg'], str(a['alg'])) for a in info.algorithms)}")
    print(f"Extensions: {', '.join(info.extensions)}")


def cmd_set_pin(dev):
    ctap = Ctap2(dev)
    if ctap.info.options.get("clientPin"):
        sys.exit("A PIN is already set. Change it in your browser or OS security-key settings.")
    ClientPin(ctap).set_pin(get_pin(confirm=True))
    print("PIN set.")


def make_client(dev):
    return Fido2Client(dev, client_data_collector=DefaultClientDataCollector(ORIGIN),
                       user_interaction=Prompt())


def cmd_test(dev, rounds):
    server = Fido2Server(PublicKeyCredentialRpEntity(id=RP_ID, name="3DGo passkey test"))
    client = make_client(dev)

    print("1. Registering a passkey (like 'Add a passkey' on a website)...")
    options, state = server.register_begin(
        USER, resident_key_requirement=ResidentKeyRequirement.REQUIRED,
        user_verification=UserVerificationRequirement.REQUIRED)
    t = time.perf_counter()
    reg = client.make_credential(options.public_key)
    t_reg = time.perf_counter() - t
    auth_data = server.register_complete(state, reg)
    cred = auth_data.credential_data
    print(f"   ok in {t_reg:.2f} s. Credential id {cred.credential_id[:8].hex()}..., "
          f"public key {type(cred.public_key).__name__}")

    print("2. Signing in with it, no username typed (discoverable passkey)...")
    times = []
    for i in range(max(1, rounds)):
        req, st = server.authenticate_begin(user_verification=UserVerificationRequirement.REQUIRED)
        t = time.perf_counter()
        sel = client.get_assertion(req.public_key)
        times.append(time.perf_counter() - t)
        resp = sel.get_response(0)
        server.authenticate_complete(st, [cred], resp)  # raises if the signature is wrong
        if i == 0:
            user_id = sel.get_assertions()[0].user["id"]
            print(f"   ok, signature verified, key returned user id {bytes(user_id).decode(errors='replace')!r}")
    if rounds > 1:
        print(f"   {len(times)} sign-ins verified: median {statistics.median(times)*1000:.0f} ms, "
              f"min {min(times)*1000:.0f} ms, max {max(times)*1000:.0f} ms")

    print("3. A tampered sign-in must fail...")
    req, st = server.authenticate_begin(user_verification=UserVerificationRequirement.REQUIRED)
    resp = client.get_assertion(req.public_key).get_response(0)
    sig = bytearray(resp.response.signature)
    sig[-1] ^= 1
    resp = dataclasses.replace(resp, response=dataclasses.replace(resp.response, signature=bytes(sig)))
    try:
        server.authenticate_complete(st, [cred], resp)
        print("   PROBLEM: a changed signature was accepted")
    except Exception:
        print("   ok, rejected")


def credman(dev):
    ctap = Ctap2(dev)
    cp = ClientPin(ctap)
    token = cp.get_pin_token(get_pin(), ClientPin.PERMISSION.CREDENTIAL_MGMT)
    return CredentialManagement(ctap, cp.protocol, token)


def cmd_list(dev):
    cm = credman(dev)
    meta = cm.get_metadata()
    print(f"Passkeys stored: {meta[CredentialManagement.RESULT.EXISTING_CRED_COUNT]}, "
          f"room for about {meta[CredentialManagement.RESULT.MAX_REMAINING_COUNT]} more")
    for rp in cm.enumerate_rps():
        rp_ent = rp[CredentialManagement.RESULT.RP]
        for c in cm.enumerate_creds(rp[CredentialManagement.RESULT.RP_ID_HASH]):
            u = c[CredentialManagement.RESULT.USER]
            print(f"  {rp_ent['id']:40s} {u.get('name')}")


def cmd_delete_test(dev):
    cm = credman(dev)
    n = 0
    for rp in cm.enumerate_rps():
        if rp[CredentialManagement.RESULT.RP]["id"] != RP_ID:
            continue
        for c in cm.enumerate_creds(rp[CredentialManagement.RESULT.RP_ID_HASH]):
            cm.delete_cred(c[CredentialManagement.RESULT.CREDENTIAL_ID])
            n += 1
    print(f"Deleted {n} test passkey(s) for {RP_ID}.")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("command", choices=["info", "set-pin", "test", "list", "delete-test"])
    ap.add_argument("--rounds", type=int, default=1, help="sign-ins to time in 'test'")
    a = ap.parse_args()
    dev = find_key()
    {"info": lambda: cmd_info(dev), "set-pin": lambda: cmd_set_pin(dev),
     "test": lambda: cmd_test(dev, a.rounds), "list": lambda: cmd_list(dev),
     "delete-test": lambda: cmd_delete_test(dev)}[a.command]()


if __name__ == "__main__":
    main()
