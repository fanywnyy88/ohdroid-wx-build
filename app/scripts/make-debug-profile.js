#!/usr/bin/env node
'use strict';

const crypto = require('crypto');
const fs = require('fs');

const [templatePath, outputPath, appCertPath, bundleName, udidList] = process.argv.slice(2);
if (!templatePath || !outputPath || !appCertPath || !bundleName || !udidList) {
    console.error('usage: make-debug-profile.js <template> <out> <app-leaf.pem> <bundle> <udid,udid>');
    process.exit(2);
}

const profile = JSON.parse(fs.readFileSync(templatePath, 'utf8'));
const appCert = fs.readFileSync(appCertPath, 'utf8').trim();
const now = Math.floor(Date.now() / 1000);

profile.uuid = crypto.randomUUID();
profile.validity = {
    'not-before': now - 60,
    'not-after': now + 365 * 24 * 60 * 60
};
profile['bundle-info']['developer-id'] = 'UML-Ohos';
profile['bundle-info']['development-certificate'] = appCert + '\n';
profile['bundle-info']['bundle-name'] = bundleName;
profile['debug-info']['device-ids'] = udidList.split(',').map((value) => value.trim()).filter(Boolean);
profile['debug-info']['device-id-type'] = 'udid';
profile.acls = { 'allowed-acls': [] };
profile.permissions = { 'restricted-permissions': [] };
profile.issuer = 'pki_internal';

fs.writeFileSync(outputPath, JSON.stringify(profile, null, 4) + '\n');
