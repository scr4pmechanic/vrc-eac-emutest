#include "self_signed_cert.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#include <plog/Log.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

#include "common/crypto/sha256.h"
#include "common/utils.h"

// libhv only defines this when it was built against OpenSSL. Everything below is
// compiled out otherwise and the callers degrade to plaintext.
#if defined(WITH_OPENSSL) && WITH_OPENSSL

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

namespace {
	constexpr const char* CERT_NAME = "eac-emu-cert.pem";
	constexpr const char* KEY_NAME = "eac-emu-key.pem";
	constexpr const char* SIG_NAME = "eac-emu-cert.sig";
	constexpr long VALIDITY_SECONDS = 60L * 60 * 24 * 3650;

	// Each row is a library pair to try, newest first. A plain array rather than a
	// braced list of initializer_lists: a range-for over the latter does not deduce.
	constexpr const char* LIBRARY_PAIRS[][2] = {
		{ "libssl-4-x64.dll", "libcrypto-4-x64.dll" },
		{ "libssl-3-x64.dll", "libcrypto-3-x64.dll" },
		{ "libssl-1_1-x64.dll", "libcrypto-1_1-x64.dll" },
	};

	// Fingerprint of the name set, so a changed bind address invalidates the old cert
	// instead of producing a hostname mismatch nobody can explain.
	std::string host_signature(const std::vector<std::string>& hosts) {
		std::string joined;
		for (const auto& host : hosts) {
			joined += host;
			joined += '\n';
		}
		return crypto::to_hex(crypto::sha256(joined.data(), joined.size()));
	}

	bool looks_like_ipv4(const std::string& host) {
		int parts = 0;
		size_t position = 0;
		while (position <= host.size()) {
			const auto next = host.find('.', position);
			const auto end = next == std::string::npos ? host.size() : next;
			if (end == position || end - position > 3) {
				return false;
			}
			position = end + 1;
			if (++parts > 4) {
				return false;
			}
			if (next == std::string::npos) {
				break;
			}
		}
		return parts == 4;
	}

	std::string build_san(const std::vector<std::string>& hosts) {
		std::string san = "DNS:localhost,IP:127.0.0.1,IP:::1";
		for (const auto& host : hosts) {
			if (host.empty() || host == "localhost" || host == "127.0.0.1") {
				continue;
			}
			san += looks_like_ipv4(host) ? ",IP:" : ",DNS:";
			san += host;
		}
		return san;
	}

	bool write_pem(const std::string& path, const bool private_key, void* object) {
		FILE* file = nullptr;
		if (fopen_s(&file, path.c_str(), "wb") != 0 || file == nullptr) {
			return false;
		}

		const bool written = private_key
			? PEM_write_PrivateKey(file, static_cast<EVP_PKEY*>(object), nullptr, nullptr, 0, nullptr, nullptr) == 1
			: PEM_write_X509(file, static_cast<X509*>(object)) == 1;

		fclose(file);
		return written;
	}

	X509* load_cert(const std::string& path) {
		FILE* file = nullptr;
		if (fopen_s(&file, path.c_str(), "rb") != 0 || file == nullptr) {
			return nullptr;
		}
		X509* cert = PEM_read_X509(file, nullptr, nullptr, nullptr);
		fclose(file);
		return cert;
	}

	// Parses and checks freshness. The name set is compared separately, by the caller.
	bool usable(const std::string& cert_path) {
		X509* cert = load_cert(cert_path);
		if (cert == nullptr) {
			return false;
		}

		const bool fresh = X509_cmp_current_time(X509_get0_notAfter(cert)) > 0;
		X509_free(cert);
		return fresh;
	}
}

bool tls::openssl_available() {
	// Asked on every launch by several callers, and LoadLibrary is not free, so the
	// answer is latched. Both halves of the library are needed before any symbol here is
	// safe to reach.
	static const bool available = [] {
		// The module directory first: the bare name only finds them if the app directory
		// happens to be on the search path, and that is exactly the assumption that made
		// this silently report "not present" while the DLLs sat in the build folder.
		const auto directory = utils::executable_directory();

		for (const auto& pair : LIBRARY_PAIRS) {
			const bool ssl = !directory.empty()
				? LoadLibraryA((directory + "\\" + pair[0]).c_str()) != nullptr
				: LoadLibraryA(pair[0]) != nullptr;
			if (!ssl) {
				continue;
			}

			const bool crypto = !directory.empty()
				? LoadLibraryA((directory + "\\" + pair[1]).c_str()) != nullptr
				: LoadLibraryA(pair[1]) != nullptr;
			if (crypto) {
				return true;
			}
		}
		return false;
	}();
	return available;
}

std::string tls::certificate_path(const std::string& directory) {
	return directory + "\\" + CERT_NAME;
}

std::string tls::key_path(const std::string& directory) {
	return directory + "\\" + KEY_NAME;
}

bool tls::ensure_certificate(const std::string& directory, const std::vector<std::string>& hosts,
	std::string& cert_path, std::string& key_path) {
	cert_path = certificate_path(directory);
	key_path = tls::key_path(directory);
	const std::string signature_path = directory + "\\" + SIG_NAME;

	const auto signature = host_signature(hosts);
	const auto stored = utils::read_file(signature_path);
	const bool signature_matches = stored.has_value() && *stored == signature;

	if (signature_matches && usable(cert_path) && utils::read_file(key_path).has_value()) {
		PLOGD.printf("Reusing the generated TLS certificate");
		return true;
	}

	PLOGI.printf("Generating a self-signed TLS certificate");

	EVP_PKEY_CTX* key_context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
	EVP_PKEY* key = nullptr;
	const bool key_ok = key_context != nullptr
		&& EVP_PKEY_keygen_init(key_context) == 1
		&& EVP_PKEY_CTX_set_rsa_keygen_bits(key_context, 2048) == 1
		&& EVP_PKEY_keygen(key_context, &key) == 1;

	if (key_context != nullptr) {
		EVP_PKEY_CTX_free(key_context);
	}
	if (!key_ok || key == nullptr) {
		PLOGE.printf("RSA key generation failed");
		return false;
	}

	X509* cert = X509_new();
	bool ok = cert != nullptr;
	if (ok) {
		ok = X509_set_version(cert, 2) == 1;
		ASN1_INTEGER_set(X509_get_serialNumber(cert), static_cast<long>(time(nullptr)));
		X509_gmtime_adj(X509_getm_notBefore(cert), 0);
		X509_gmtime_adj(X509_getm_notAfter(cert), VALIDITY_SECONDS);
		ok = ok && X509_set_pubkey(cert, key) == 1;

		const X509_NAME* name = X509_get_subject_name(cert);
		ok = ok && X509_NAME_add_entry_by_txt(const_cast<X509_NAME*>(name), "CN", MBSTRING_ASC,
			reinterpret_cast<const unsigned char*>("vrc-eac-emutest"), -1, -1, 0) == 1;
		ok = ok && X509_set_issuer_name(cert, name) == 1;

		// Trust anchor, so the client can verify against this file alone.
		X509V3_CTX context;
		X509V3_set_ctx_nodb(&context);
		X509V3_set_ctx(&context, cert, cert, nullptr, nullptr, 0);

		const auto san = build_san(hosts);
		X509_EXTENSION* san_extension = X509V3_EXT_conf_nid(
			nullptr, &context, NID_subject_alt_name, const_cast<char*>(san.c_str()));
		if (san_extension != nullptr) {
			X509_add_ext(cert, san_extension, -1);
			X509_EXTENSION_free(san_extension);
		} else {
			PLOGW.printf("Could not attach the subjectAltName extension");
		}

		X509_EXTENSION* basic = X509V3_EXT_conf_nid(
			nullptr, &context, NID_basic_constraints, const_cast<char*>("critical,CA:TRUE"));
		if (basic != nullptr) {
			X509_add_ext(cert, basic, -1);
			X509_EXTENSION_free(basic);
		}

		ok = ok && X509_sign(cert, key, EVP_sha256()) > 0;
	}

	if (!ok) {
		PLOGE.printf("Certificate generation failed");
		if (cert != nullptr) {
			X509_free(cert);
		}
		EVP_PKEY_free(key);
		return false;
	}

	const bool written = write_pem(key_path, true, key) && write_pem(cert_path, false, cert);
	X509_free(cert);
	EVP_PKEY_free(key);

	if (!written) {
		PLOGE.printf("Could not write the certificate to %s", directory.c_str());
		return false;
	}

	utils::write_file(signature_path, signature);
	PLOGI.printf("Self-signed certificate ready (%s)", cert_path.c_str());
	return true;
}

bool tls::certificate_available(const std::string& directory, std::string& cert_path) {
	cert_path = certificate_path(directory);
	if (!usable(cert_path)) {
		cert_path.clear();
		return false;
	}
	return true;
}

#else

bool tls::openssl_available() {
	return false;
}

std::string tls::certificate_path(const std::string& directory) {
	return directory + "\\eac-emu-cert.pem";
}

std::string tls::key_path(const std::string& directory) {
	return directory + "\\eac-emu-key.pem";
}

bool tls::ensure_certificate(const std::string&, const std::vector<std::string>&,
	std::string& cert_path, std::string& key_path) {
	PLOGW.printf("libhv was built without OpenSSL, TLS is unavailable");
	cert_path.clear();
	key_path.clear();
	return false;
}

bool tls::certificate_available(const std::string&, std::string& cert_path) {
	cert_path.clear();
	return false;
}

#endif