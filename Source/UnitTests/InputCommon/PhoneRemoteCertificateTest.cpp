// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <string>

#include <sys/stat.h>

#include <gtest/gtest.h>
#include <mbedtls/pk.h>
#include <mbedtls/x509_crt.h>

#include "Common/FileUtil.h"
#include "InputCommon/ControllerInterface/PhoneRemote/Certificate.h"

using namespace ciface::PhoneRemote;

namespace
{
class ParsedCertificate
{
public:
  explicit ParsedCertificate(const std::string& pem)
  {
    mbedtls_x509_crt_init(&crt);
    result = mbedtls_x509_crt_parse(&crt, reinterpret_cast<const unsigned char*>(pem.c_str()),
                                    pem.size() + 1);
  }
  ~ParsedCertificate() { mbedtls_x509_crt_free(&crt); }

  mbedtls_x509_crt crt;
  int result;
};

std::chrono::sys_days ToDays(const mbedtls_x509_time& t)
{
  return std::chrono::year_month_day{std::chrono::year{t.year},
                                     std::chrono::month{static_cast<unsigned>(t.mon)},
                                     std::chrono::day{static_cast<unsigned>(t.day)}};
}

long ValidityDays(const std::string& cert_pem)
{
  ParsedCertificate cert(cert_pem);
  EXPECT_EQ(cert.result, 0);
  return (ToDays(cert.crt.valid_to) - ToDays(cert.crt.valid_from)).count();
}

class TempDir
{
public:
  TempDir() : path(File::CreateTempDir() + "/") {}
  ~TempDir() { File::DeleteDirRecursively(path); }
  std::string path;
};
}  // namespace

TEST(PhoneRemoteCertificate, GeneratedPairParsesAndMatches)
{
  const auto pair = GenerateCertificate();
  ASSERT_TRUE(pair.has_value());

  ParsedCertificate cert(pair->cert_pem);
  ASSERT_EQ(cert.result, 0);

  mbedtls_pk_context key;
  mbedtls_pk_init(&key);
  ASSERT_EQ(mbedtls_pk_parse_key(&key,
                                 reinterpret_cast<const unsigned char*>(pair->key_pem.c_str()),
                                 pair->key_pem.size() + 1, nullptr, 0),
            0);
  EXPECT_EQ(mbedtls_pk_check_pair(&cert.crt.pk, &key), 0);
  mbedtls_pk_free(&key);

  char subject[256];
  ASSERT_GT(mbedtls_x509_dn_gets(subject, sizeof(subject), &cert.crt.subject), 0);
  EXPECT_NE(std::string(subject).find("CN=Dolphin Phone Remote"), std::string::npos);
}

TEST(PhoneRemoteCertificate, ValidityIs397Days)
{
  const auto pair = GenerateCertificate();
  ASSERT_TRUE(pair.has_value());
  const long days = ValidityDays(pair->cert_pem);
  EXPECT_GE(days, 396);
  EXPECT_LE(days, 398);
}

TEST(PhoneRemoteCertificate, LoadOrCreatePersistsAndReuses)
{
  TempDir dir;
  const auto first = LoadOrCreateCertificate(dir.path);
  ASSERT_TRUE(first.has_value());
  EXPECT_TRUE(File::Exists(dir.path + "cert.pem"));
  EXPECT_TRUE(File::Exists(dir.path + "key.pem"));

  const auto second = LoadOrCreateCertificate(dir.path);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->cert_pem, first->cert_pem);
  EXPECT_EQ(second->key_pem, first->key_pem);
}

TEST(PhoneRemoteCertificate, CorruptFilesAreRegenerated)
{
  TempDir dir;
  ASSERT_TRUE(LoadOrCreateCertificate(dir.path).has_value());
  ASSERT_TRUE(File::WriteStringToFile(dir.path + "cert.pem", "lixo"));

  const auto pair = LoadOrCreateCertificate(dir.path);
  ASSERT_TRUE(pair.has_value());
  EXPECT_EQ(ParsedCertificate(pair->cert_pem).result, 0);

  std::string on_disk;
  ASSERT_TRUE(File::ReadFileToString(dir.path + "cert.pem", on_disk));
  EXPECT_EQ(on_disk, pair->cert_pem);
}

TEST(PhoneRemoteCertificate, KeyFileIsOwnerOnly)
{
  TempDir dir;
  ASSERT_TRUE(LoadOrCreateCertificate(dir.path).has_value());
  struct stat st;
  ASSERT_EQ(stat((dir.path + "key.pem").c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0600);
}

TEST(PhoneRemoteCertificate, LooseKeyPermissionsAreRegenerated)
{
  TempDir dir;
  const auto first = LoadOrCreateCertificate(dir.path);
  ASSERT_TRUE(first.has_value());
  ASSERT_EQ(chmod((dir.path + "key.pem").c_str(), 0644), 0);

  const auto second = LoadOrCreateCertificate(dir.path);
  ASSERT_TRUE(second.has_value());
  EXPECT_NE(second->key_pem, first->key_pem);

  struct stat st;
  ASSERT_EQ(stat((dir.path + "key.pem").c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0600);
}

TEST(PhoneRemoteCertificate, ExpiringCertificateIsRegenerated)
{
  TempDir dir;
  const auto short_lived = GenerateCertificate(3);
  ASSERT_TRUE(short_lived.has_value());
  ASSERT_TRUE(File::WriteStringToFile(dir.path + "cert.pem", short_lived->cert_pem));
  ASSERT_TRUE(File::WriteStringToFile(dir.path + "key.pem", short_lived->key_pem));

  const auto pair = LoadOrCreateCertificate(dir.path);
  ASSERT_TRUE(pair.has_value());
  EXPECT_NE(pair->cert_pem, short_lived->cert_pem);
  EXPECT_GE(ValidityDays(pair->cert_pem), 396);
}

// The pairing code survives restarts, so a controller saved to a phone's home screen keeps
// working; like the key, it is readable by the owner only.
TEST(PhoneRemotePairingToken, IsCreatedOnceAndReused)
{
  TempDir dir;
  const auto first = LoadOrCreatePairingToken(dir.path);
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->size(), 32u);
  EXPECT_EQ(first->find_first_not_of("0123456789abcdef"), std::string::npos);

  const auto second = LoadOrCreatePairingToken(dir.path);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(*second, *first);

  struct stat st;
  ASSERT_EQ(stat((dir.path + "pairing_token").c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & (S_IRWXG | S_IRWXO), 0u);
}

TEST(PhoneRemotePairingToken, BadOrExposedFilesAreReplaced)
{
  TempDir dir;
  const auto first = LoadOrCreatePairingToken(dir.path);
  ASSERT_TRUE(first.has_value());
  const std::string path = dir.path + "pairing_token";

  // Not a token.
  ASSERT_TRUE(File::WriteStringToFile(path, "hello"));
  ASSERT_EQ(chmod(path.c_str(), S_IRUSR | S_IWUSR), 0);
  const auto replaced = LoadOrCreatePairingToken(dir.path);
  ASSERT_TRUE(replaced.has_value());
  EXPECT_EQ(replaced->size(), 32u);
  EXPECT_NE(*replaced, "hello");

  // Readable by others: no longer a secret.
  ASSERT_EQ(chmod(path.c_str(), S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH), 0);
  const auto after_exposure = LoadOrCreatePairingToken(dir.path);
  ASSERT_TRUE(after_exposure.has_value());
  EXPECT_NE(*after_exposure, *replaced);
}

// The stored pairing code can be thrown away: phones that had it must scan the QR code again.
TEST(PhoneRemotePairingToken, RenewReplacesTheStoredToken)
{
  TempDir dir;
  const auto first = LoadOrCreatePairingToken(dir.path);
  ASSERT_TRUE(first.has_value());

  const auto renewed = RenewPairingToken(dir.path);
  ASSERT_TRUE(renewed.has_value());
  EXPECT_EQ(renewed->size(), 32u);
  EXPECT_NE(*renewed, *first);
  EXPECT_EQ(LoadOrCreatePairingToken(dir.path), renewed);
}
