#!/usr/bin/env node
// Signing tool for WebSocket-transport OTA images (no dependencies, Node >= 18).
//
//   node bin/ws-sign-firmware.mjs keygen <dir>
//       writes <dir>/ota-signing-key.pem (keep offline!) and prints the
//       public key hex for WS_OTA_PUBKEY (firmware) and FIRMWARE_PUBKEY (proxy).
//
//   node bin/ws-sign-firmware.mjs sign <key.pem> <firmware.bin> <version> <board> [out-dir]
//       copies the image to <out-dir>/meshcore-ws-<board>-<version>.bin and writes
//       the sidecar .bin.json {version, board, signature} that the proxy's
//       FIRMWARE_DIR expects. The signature is ed25519 over the image's SHA-256.
import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

function pubHex(publicKey) {
  return Buffer.from(publicKey.export({ format: 'jwk' }).x, 'base64url').toString('hex');
}

function keygen(dir) {
  fs.mkdirSync(dir, { recursive: true });
  const file = path.join(dir, 'ota-signing-key.pem');
  if (fs.existsSync(file)) throw new Error(`${file} already exists — refusing to overwrite`);
  const { publicKey, privateKey } = crypto.generateKeyPairSync('ed25519');
  fs.writeFileSync(file, privateKey.export({ format: 'pem', type: 'pkcs8' }), { mode: 0o600 });
  console.log(`private key: ${file}  (keep it offline, never commit it)`);
  console.log(`public key:  ${pubHex(publicKey)}`);
  console.log('  firmware build flag: -D WS_OTA_PUBKEY=\'"<public key>"\'');
  console.log('  proxy .env:          FIRMWARE_PUBKEY=<public key>');
}

function sign(keyFile, bin, version, board, outDir = path.dirname(bin)) {
  if (!/^[A-Za-z0-9._-]+$/.test(version) || !/^[A-Za-z0-9._-]+$/.test(board)) {
    throw new Error('version and board may only contain letters, digits, . _ -');
  }
  const privateKey = crypto.createPrivateKey(fs.readFileSync(keyFile));
  const image = fs.readFileSync(bin);
  const sha256 = crypto.createHash('sha256').update(image).digest();
  const signature = crypto.sign(null, sha256, privateKey);
  const ok = crypto.verify(null, sha256, crypto.createPublicKey(privateKey), signature);
  if (!ok) throw new Error('self-check of the signature failed');

  fs.mkdirSync(outDir, { recursive: true });
  const name = `meshcore-ws-${board}-${version}.bin`;
  const out = path.join(outDir, name);
  if (path.resolve(out) !== path.resolve(bin)) fs.copyFileSync(bin, out);
  fs.writeFileSync(`${out}.json`, JSON.stringify({ version, board, signature: signature.toString('hex') }, null, 2) + '\n');
  console.log(`${out}  (${image.length} bytes, sha256 ${sha256.toString('hex')})`);
  console.log(`${out}.json`);
  console.log(`public key: ${pubHex(crypto.createPublicKey(privateKey))}`);
}

const [cmd, ...args] = process.argv.slice(2);
try {
  if (cmd === 'keygen' && args.length === 1) keygen(args[0]);
  else if (cmd === 'sign' && args.length >= 4) sign(...args);
  else {
    console.error('usage:\n  ws-sign-firmware.mjs keygen <dir>\n  ws-sign-firmware.mjs sign <key.pem> <firmware.bin> <version> <board> [out-dir]');
    process.exit(2);
  }
} catch (err) {
  console.error(err.message);
  process.exit(1);
}
