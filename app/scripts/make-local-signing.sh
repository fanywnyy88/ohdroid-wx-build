#!/usr/bin/env bash
# make-local-signing.sh — create a local debug signing chain and sign the HAP.
#
# Usage:
#   DEVECO_SDK_HOME=<sdk root> scripts/make-local-signing.sh [unsigned.hap] [signed.hap]
#
# The SDK root is the directory that contains default/openharmony/toolchains.
# The script stores a locally generated development key pair, CA chain and
# profile under .local/signing/. It never prints the password and refuses to
# overwrite an existing signing set.
set -eo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SDK="${DEVECO_SDK_HOME:-${HARMONY_HOME:+$HARMONY_HOME/sdk}}"
[ -n "$SDK" ] || {
    echo "FAIL: set DEVECO_SDK_HOME to the HarmonyOS SDK root (contains default/openharmony)" >&2
    exit 1
}
SIGN_TOOL="$SDK/default/openharmony/toolchains/lib/hap-sign-tool.jar"
TEMPLATE="$SDK/default/openharmony/toolchains/lib/UnsgnedDebugProfileTemplate.json"
[ -f "$SIGN_TOOL" ] || { echo "FAIL: missing $SIGN_TOOL" >&2; exit 1; }
[ -f "$TEMPLATE" ] || { echo "FAIL: missing $TEMPLATE" >&2; exit 1; }

HAP_IN="${1:-$ROOT/entry/build/default/outputs/default/entry-default-unsigned.hap}"
HAP_OUT="${2:-$ROOT/entry/build/default/outputs/default/entry-default-local-signed.hap}"
[ -f "$HAP_IN" ] || { echo "FAIL: missing unsigned HAP: $HAP_IN" >&2; exit 1; }

SIGN_DIR="$ROOT/.local/signing"
mkdir -p "$SIGN_DIR"
chmod 700 "$SIGN_DIR"

if [ ! -f "$SIGN_DIR/passwords.env" ]; then
    (umask 077; printf 'KEY_PWD=%s\n' "$(openssl rand -hex 24)" > "$SIGN_DIR/passwords.env")
fi
# shellcheck disable=SC1091
. "$SIGN_DIR/passwords.env"
PWD_VALUE="$KEY_PWD"
export PWD_VALUE

BUNDLE_NAME="$(node -e 'const fs=require("fs");const s=fs.readFileSync(process.argv[1],"utf8");const m=s.match(/"bundleName"\s*:\s*"([^"]+)"/);if(!m)process.exit(1);process.stdout.write(m[1])' "$ROOT/AppScope/app.json5")"
[ -n "$BUNDLE_NAME" ] || { echo "FAIL: cannot read bundleName" >&2; exit 1; }

UDID_TABLET="${UDID_TABLET:?set UDID_TABLET to the tablet UDID}"
UDID_2IN1="${UDID_2IN1:?set UDID_2IN1 to the 2in1 UDID}"

ROOT_SUBJECT="C=CN,O=UML-Ohos,OU=Development,CN=UML Ohos Dev Root CA"
SUB_SUBJECT="C=CN,O=UML-Ohos,OU=Development,CN=UML Ohos Dev Sub CA"
APP_SUBJECT="C=CN,O=UML-Ohos,OU=Development,CN=UML Ohos Dev App"
PROFILE_SUBJECT="C=CN,O=UML-Ohos,OU=Development,CN=UML Ohos Dev Profile"

tool() {
    java -jar "$SIGN_TOOL" "$@"
}

if [ ! -f "$SIGN_DIR/root.p12" ]; then
    echo "== generate root CA =="
    tool generate-keypair -keyAlias root -keyAlg ECC -keySize NIST-P-256 \
        -keystoreFile "$SIGN_DIR/root.p12" -keystorePwd "$PWD_VALUE" -keyPwd "$PWD_VALUE"
    tool generate-ca -keyAlias root -keyPwd "$PWD_VALUE" -keyAlg ECC -keySize NIST-P-256 \
        -subject "$ROOT_SUBJECT" -validity 3650 -signAlg SHA256withECDSA \
        -keystoreFile "$SIGN_DIR/root.p12" -keystorePwd "$PWD_VALUE" \
        -outFile "$SIGN_DIR/root.cer"
fi

if [ ! -f "$SIGN_DIR/sub.p12" ]; then
    echo "== generate sub CA =="
    tool generate-keypair -keyAlias sub -keyAlg ECC -keySize NIST-P-256 \
        -keystoreFile "$SIGN_DIR/sub.p12" -keystorePwd "$PWD_VALUE" -keyPwd "$PWD_VALUE"
    tool generate-ca -keyAlias sub -keyPwd "$PWD_VALUE" -keyAlg ECC -keySize NIST-P-256 \
        -issuer "$ROOT_SUBJECT" -issuerKeyAlias root -issuerKeyPwd "$PWD_VALUE" \
        -issuerKeystoreFile "$SIGN_DIR/root.p12" -issuerKeystorePwd "$PWD_VALUE" \
        -subject "$SUB_SUBJECT" -validity 3650 -signAlg SHA256withECDSA \
        -keystoreFile "$SIGN_DIR/sub.p12" -keystorePwd "$PWD_VALUE" \
        -outFile "$SIGN_DIR/sub.cer"
fi

if [ ! -f "$SIGN_DIR/app.p12" ]; then
    echo "== generate app certificate =="
    tool generate-keypair -keyAlias app -keyAlg ECC -keySize NIST-P-256 \
        -keystoreFile "$SIGN_DIR/app.p12" -keystorePwd "$PWD_VALUE" -keyPwd "$PWD_VALUE"
    tool generate-app-cert -keyAlias app -keyPwd "$PWD_VALUE" \
        -issuer "$SUB_SUBJECT" -issuerKeyAlias sub -issuerKeyPwd "$PWD_VALUE" \
        -issuerKeystoreFile "$SIGN_DIR/sub.p12" -issuerKeystorePwd "$PWD_VALUE" \
        -subject "$APP_SUBJECT" -validity 3650 -signAlg SHA256withECDSA \
        -keystoreFile "$SIGN_DIR/app.p12" -keystorePwd "$PWD_VALUE" \
        -outForm certChain -rootCaCertFile "$SIGN_DIR/root.cer" \
        -subCaCertFile "$SIGN_DIR/sub.cer" -outFile "$SIGN_DIR/app-chain.cer"
fi

if [ ! -f "$SIGN_DIR/profile.p12" ]; then
    echo "== generate profile certificate =="
    tool generate-keypair -keyAlias profile -keyAlg ECC -keySize NIST-P-256 \
        -keystoreFile "$SIGN_DIR/profile.p12" -keystorePwd "$PWD_VALUE" -keyPwd "$PWD_VALUE"
    tool generate-profile-cert -keyAlias profile -keyPwd "$PWD_VALUE" \
        -issuer "$SUB_SUBJECT" -issuerKeyAlias sub -issuerKeyPwd "$PWD_VALUE" \
        -issuerKeystoreFile "$SIGN_DIR/sub.p12" -issuerKeystorePwd "$PWD_VALUE" \
        -subject "$PROFILE_SUBJECT" -validity 3650 -signAlg SHA256withECDSA \
        -keystoreFile "$SIGN_DIR/profile.p12" -keystorePwd "$PWD_VALUE" \
        -outForm certChain -rootCaCertFile "$SIGN_DIR/root.cer" \
        -subCaCertFile "$SIGN_DIR/sub.cer" -outFile "$SIGN_DIR/profile-chain.cer"
fi

if [ ! -f "$SIGN_DIR/app-leaf.pem" ]; then
    node -e '
const fs = require("fs");
const text = fs.readFileSync(process.argv[1], "utf8");
const match = text.match(/-----BEGIN CERTIFICATE-----[\s\S]*?-----END CERTIFICATE-----/);
if (!match) process.exit(1);
fs.writeFileSync(process.argv[2], match[0] + "\n");
' "$SIGN_DIR/app-chain.cer" "$SIGN_DIR/app-leaf.pem"
fi

echo "== generate debug profile =="
node "$ROOT/scripts/make-debug-profile.js" \
    "$TEMPLATE" "$SIGN_DIR/profile.json" "$SIGN_DIR/app-leaf.pem" \
    "$BUNDLE_NAME" "$UDID_TABLET,$UDID_2IN1"

echo "== sign profile =="
tool sign-profile -mode localSign -keyAlias profile -keyPwd "$PWD_VALUE" \
    -profileCertFile "$SIGN_DIR/profile-chain.cer" \
    -inFile "$SIGN_DIR/profile.json" -signAlg SHA256withECDSA \
    -keystoreFile "$SIGN_DIR/profile.p12" -keystorePwd "$PWD_VALUE" \
    -outFile "$SIGN_DIR/profile.p7b"

echo "== sign HAP =="
tool sign-app -mode localSign -keyAlias app -keyPwd "$PWD_VALUE" \
    -appCertFile "$SIGN_DIR/app-chain.cer" -profileFile "$SIGN_DIR/profile.p7b" \
    -profileSigned 1 -inFile "$HAP_IN" -signAlg SHA256withECDSA \
    -keystoreFile "$SIGN_DIR/app.p12" -keystorePwd "$PWD_VALUE" \
    -outFile "$HAP_OUT" -compatibleVersion 22 -signCode 1

echo "== verify HAP =="
tool verify-app -inFile "$HAP_OUT" -outCertChain "$SIGN_DIR/verify-chain.cer" \
    -outProfile "$SIGN_DIR/verify-profile.p7b"

echo "OK: $HAP_OUT"
