// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <optional>
#include <string>

namespace ciface::PhoneRemote
{
constexpr int CERTIFICATE_VALIDITY_DAYS = 397;
// A stored certificate closer than this to expiring is replaced.
constexpr int CERTIFICATE_RENEW_DAYS = 7;

struct CertificatePair
{
  std::string cert_pem;
  std::string key_pem;
};

// EC P-256 key and a self-signed SHA-256 certificate with CN "Dolphin Phone Remote",
// valid from now for `validity_days`.
std::optional<CertificatePair> GenerateCertificate(int validity_days = CERTIFICATE_VALIDITY_DAYS);

// Reads <dir>/cert.pem and <dir>/key.pem. If either is missing, does not parse, does not match
// the other, or the certificate expires within CERTIFICATE_RENEW_DAYS, generates a new pair and
// writes it to `dir` (which must end with a path separator).
std::optional<CertificatePair> LoadOrCreateCertificate(const std::string& dir);

// The pairing code the QR code carries, kept in <dir>/pairing_token so it stays the same across
// restarts (a controller saved to a phone's home screen keeps working). A new one is made when
// the file is missing, is not a token, or is readable by anyone but its owner.
std::optional<std::string> LoadOrCreatePairingToken(const std::string& dir);
// Replaces the stored pairing code with a new one, revoking the old: every phone has to scan
// the QR code again.
std::optional<std::string> RenewPairingToken(const std::string& dir);
}  // namespace ciface::PhoneRemote
