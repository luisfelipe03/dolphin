// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "InputCommon/ControllerInterface/PhoneRemote/Certificate.h"

#include <array>
#include <chrono>
#include <string_view>

#include <cerrno>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fmt/chrono.h>
#include <fmt/format.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

#include "Common/FileUtil.h"
#include "Common/Logging/Log.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Server.h"

namespace ciface::PhoneRemote
{
namespace
{
constexpr std::string_view SUBJECT = "CN=Dolphin Phone Remote";
constexpr std::string_view PERSONALIZATION = "dolphin-phone-remote-cert";
constexpr size_t PEM_BUFFER_SIZE = 4096;
constexpr size_t SERIAL_SIZE = 16;

// RAII wrapper for the mbedtls contexts used while generating a certificate.
struct GeneratorContext
{
  GeneratorContext()
  {
    mbedtls_entropy_init(&entropy);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_pk_init(&key);
    mbedtls_x509write_crt_init(&crt);
    mbedtls_mpi_init(&serial);
  }
  ~GeneratorContext()
  {
    mbedtls_mpi_free(&serial);
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&key);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&entropy);
  }
  GeneratorContext(const GeneratorContext&) = delete;
  GeneratorContext& operator=(const GeneratorContext&) = delete;

  mbedtls_entropy_context entropy;
  mbedtls_ctr_drbg_context drbg;
  mbedtls_pk_context key;
  mbedtls_x509write_cert crt;
  mbedtls_mpi serial;
};

std::string FormatX509Time(std::chrono::system_clock::time_point time)
{
  return fmt::format("{:%Y%m%d%H%M%S}", std::chrono::floor<std::chrono::seconds>(time));
}

std::chrono::system_clock::time_point ToTimePoint(const mbedtls_x509_time& t)
{
  using namespace std::chrono;
  const sys_days date = year_month_day{year{t.year}, month{static_cast<unsigned>(t.mon)},
                                       day{static_cast<unsigned>(t.day)}};
  return date + hours{t.hour} + minutes{t.min} + seconds{t.sec};
}

const unsigned char* AsBytes(const std::string& s)
{
  return reinterpret_cast<const unsigned char*>(s.c_str());
}

// A regular file (not a symlink) owned by us and not accessible to group or others.
bool IsPrivateFile(const std::string& path)
{
  struct stat st;
  return lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
         (st.st_mode & (S_IRWXG | S_IRWXO)) == 0;
}

// Replaces `path` with a new file that is created owner-only (0600) from the start, so the key
// is never readable by others, not even briefly.
bool WritePrivateFile(const std::string& path, std::string_view contents)
{
  if (unlink(path.c_str()) != 0 && errno != ENOENT)
    return false;

  const int fd =
      open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, S_IRUSR | S_IWUSR);
  if (fd < 0)
    return false;

  bool ok = true;
  while (!contents.empty())
  {
    const ssize_t written = write(fd, contents.data(), contents.size());
    if (written < 0 && errno == EINTR)
      continue;
    if (written <= 0)
    {
      ok = false;
      break;
    }
    contents.remove_prefix(static_cast<size_t>(written));
  }

  if (close(fd) != 0)
    ok = false;
  if (!ok)
    unlink(path.c_str());
  return ok;
}

// True when the pair parses, the key matches the certificate, and it is not about to expire.
bool IsUsable(const CertificatePair& pair)
{
  mbedtls_x509_crt crt;
  mbedtls_pk_context key;
  mbedtls_x509_crt_init(&crt);
  mbedtls_pk_init(&key);

  bool usable =
      mbedtls_x509_crt_parse(&crt, AsBytes(pair.cert_pem), pair.cert_pem.size() + 1) == 0 &&
      mbedtls_pk_parse_key(&key, AsBytes(pair.key_pem), pair.key_pem.size() + 1, nullptr, 0) == 0 &&
      mbedtls_pk_check_pair(&crt.pk, &key) == 0;
  if (usable)
  {
    const auto renew_at = ToTimePoint(crt.valid_to) - std::chrono::days{CERTIFICATE_RENEW_DAYS};
    usable = std::chrono::system_clock::now() < renew_at;
  }

  mbedtls_pk_free(&key);
  mbedtls_x509_crt_free(&crt);
  return usable;
}
}  // namespace

std::optional<CertificatePair> GenerateCertificate(int validity_days)
{
  GeneratorContext ctx;

  if (mbedtls_ctr_drbg_seed(&ctx.drbg, mbedtls_entropy_func, &ctx.entropy,
                            reinterpret_cast<const unsigned char*>(PERSONALIZATION.data()),
                            PERSONALIZATION.size()) != 0)
  {
    return std::nullopt;
  }

  if (mbedtls_pk_setup(&ctx.key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0 ||
      mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(ctx.key), mbedtls_ctr_drbg_random,
                          &ctx.drbg) != 0)
  {
    return std::nullopt;
  }

  // Random positive serial number.
  std::array<unsigned char, SERIAL_SIZE> serial_bytes;
  if (mbedtls_ctr_drbg_random(&ctx.drbg, serial_bytes.data(), serial_bytes.size()) != 0)
    return std::nullopt;
  serial_bytes[0] &= 0x7F;
  serial_bytes[0] |= 0x01;
  if (mbedtls_mpi_read_binary(&ctx.serial, serial_bytes.data(), serial_bytes.size()) != 0)
    return std::nullopt;

  const auto now = std::chrono::system_clock::now();
  const std::string not_before = FormatX509Time(now);
  const std::string not_after = FormatX509Time(now + std::chrono::days{validity_days});
  const std::string subject(SUBJECT);

  mbedtls_x509write_crt_set_version(&ctx.crt, MBEDTLS_X509_CRT_VERSION_3);
  mbedtls_x509write_crt_set_md_alg(&ctx.crt, MBEDTLS_MD_SHA256);
  mbedtls_x509write_crt_set_subject_key(&ctx.crt, &ctx.key);
  mbedtls_x509write_crt_set_issuer_key(&ctx.crt, &ctx.key);

  if (mbedtls_x509write_crt_set_subject_name(&ctx.crt, subject.c_str()) != 0 ||
      mbedtls_x509write_crt_set_issuer_name(&ctx.crt, subject.c_str()) != 0 ||
      mbedtls_x509write_crt_set_serial(&ctx.crt, &ctx.serial) != 0 ||
      mbedtls_x509write_crt_set_validity(&ctx.crt, not_before.c_str(), not_after.c_str()) != 0 ||
      mbedtls_x509write_crt_set_basic_constraints(&ctx.crt, 0, -1) != 0)
  {
    return std::nullopt;
  }

  std::array<unsigned char, PEM_BUFFER_SIZE> cert_buffer{};
  std::array<unsigned char, PEM_BUFFER_SIZE> key_buffer{};
  if (mbedtls_x509write_crt_pem(&ctx.crt, cert_buffer.data(), cert_buffer.size(),
                                mbedtls_ctr_drbg_random, &ctx.drbg) != 0 ||
      mbedtls_pk_write_key_pem(&ctx.key, key_buffer.data(), key_buffer.size()) != 0)
  {
    return std::nullopt;
  }

  return CertificatePair{reinterpret_cast<const char*>(cert_buffer.data()),
                         reinterpret_cast<const char*>(key_buffer.data())};
}

std::optional<CertificatePair> LoadOrCreateCertificate(const std::string& dir)
{
  const std::string cert_path = dir + "cert.pem";
  const std::string key_path = dir + "key.pem";

  CertificatePair stored;
  if (IsPrivateFile(key_path) && File::ReadFileToString(cert_path, stored.cert_pem) &&
      File::ReadFileToString(key_path, stored.key_pem) && IsUsable(stored))
  {
    return stored;
  }

  auto pair = GenerateCertificate();
  if (!pair)
  {
    ERROR_LOG_FMT(CONTROLLERINTERFACE, "PhoneRemote: failed to generate a certificate");
    return std::nullopt;
  }

  if (!File::CreateFullPath(dir) || !WritePrivateFile(key_path, pair->key_pem) ||
      !File::WriteStringToFile(cert_path, pair->cert_pem))
  {
    // The pair still works for this session; it just will not be reused next time.
    WARN_LOG_FMT(CONTROLLERINTERFACE, "PhoneRemote: could not save the certificate to {}", dir);
  }

  return pair;
}

std::optional<std::string> LoadOrCreatePairingToken(const std::string& dir)
{
  const std::string path = dir + "pairing_token";

  std::string stored;
  if (IsPrivateFile(path) && File::ReadFileToString(path, stored) && stored.size() == 32 &&
      stored.find_first_not_of("0123456789abcdef") == std::string::npos)
  {
    return stored;
  }

  std::string token = GeneratePairingToken();
  if (!File::CreateFullPath(dir) || !WritePrivateFile(path, token))
    return std::nullopt;
  return token;
}

std::optional<std::string> RenewPairingToken(const std::string& dir)
{
  std::string token = GeneratePairingToken();
  if (!File::CreateFullPath(dir) || !WritePrivateFile(dir + "pairing_token", token))
    return std::nullopt;
  return token;
}
}  // namespace ciface::PhoneRemote
