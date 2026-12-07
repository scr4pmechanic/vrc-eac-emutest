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

// TLS is the only transport, so a build without OpenSSL is a configure mistake rather
// than a supported configuration. The configure step already refuses to run without it;
// this catches a stale build tree.
#if !defined(WITH_OPENSSL) || !WITH_OPENSSL
#error "OpenSSL is required: configure with OpenSSL installed, then delete the build directory"
#endif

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

	bool write_pem_cstr(const char* path, const bool private_key, void* object) {
		FILE* file = nullptr;
		if (path == nullptr || fopen_s(&file, path, "wb") != 0 || file == nullptr) {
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

		const ASN1_TIME* expiry = X509_get0_notAfter(cert);
		const bool fresh = expiry != nullptr && X509_cmp_current_time(expiry) > 0;
		X509_free(cert);
		return fresh;
	}

	// Stage numbers for the guard below. A fault or a plain failure is reported with the
	// step it happened on, so an OpenSSL-side crash names itself instead of just ending
	// the process with nothing in the log.
	enum generation_stage : int {
		stage_ok = 0,
		stage_key_context = 1,
		stage_keygen_init = 2,
		stage_keygen_bits = 3,
		stage_keygen = 4,
		stage_cert_new = 5,
		stage_cert_fields = 6,
		stage_cert_name = 7,
		stage_cert_extensions = 8,
		stage_cert_sign = 9,
		stage_write_files = 10,
	};

	struct seh_generation_state {
		const char* cert_path;
		const char* key_path;
		const char* san;
		int* stage;
		bool* san_failed;
		EVP_PKEY_CTX** key_context;
		EVP_PKEY** key;
		X509** cert;
		X509_EXTENSION** extension;
	};

	// Plain C-like struct of pointers/scalars only—no references, temporaries, or unwinding objects.
	int generate_pair_seh_body(seh_generation_state* state) {
		int result = 1;

		__try {
			*state->stage = stage_key_context;
			*state->key_context = EVP_PKEY_CTX_new_id(EVP_PKEY_RSA, nullptr);
			if (*state->key_context == nullptr) {
				__leave;
			}

			*state->stage = stage_keygen_init;
			if (EVP_PKEY_keygen_init(*state->key_context) != 1) {
				__leave;
			}

			*state->stage = stage_keygen_bits;
			if (EVP_PKEY_CTX_set_rsa_keygen_bits(*state->key_context, 2048) != 1) {
				__leave;
			}

			*state->stage = stage_keygen;
			if (EVP_PKEY_keygen(*state->key_context, state->key) != 1 || *state->key == nullptr) {
				__leave;
			}

			*state->stage = stage_cert_new;
			*state->cert = X509_new();
			if (*state->cert == nullptr) {
				__leave;
			}

			*state->stage = stage_cert_fields;
			if (X509_set_version(*state->cert, 2) != 1) {
				__leave;
			}
			ASN1_INTEGER_set(X509_get_serialNumber(*state->cert), static_cast<long>(time(nullptr)));
			X509_gmtime_adj(X509_getm_notBefore(*state->cert), 0);
			X509_gmtime_adj(X509_getm_notAfter(*state->cert), VALIDITY_SECONDS);
			if (X509_set_pubkey(*state->cert, *state->key) != 1) {
				__leave;
			}

			*state->stage = stage_cert_name;
			const X509_NAME* name = X509_get_subject_name(*state->cert);
			if (name == nullptr) {
				__leave;
			}
			if (X509_NAME_add_entry_by_txt(const_cast<X509_NAME*>(name), "CN", MBSTRING_ASC,
				reinterpret_cast<const unsigned char*>("vrc-eac-emutest"), -1, -1, 0) != 1) {
				__leave;
			}
			if (X509_set_issuer_name(*state->cert, const_cast<X509_NAME*>(name)) != 1) {
				__leave;
			}

			*state->stage = stage_cert_extensions;
			// Trust anchor, so the client can verify against this file alone.
			X509V3_CTX context;
			X509V3_set_ctx_nodb(&context);
			X509V3_set_ctx(&context, *state->cert, *state->cert, nullptr, nullptr, 0);

			*state->extension = X509V3_EXT_conf_nid(nullptr, &context, NID_subject_alt_name, const_cast<char*>(state->san));
			if (*state->extension != nullptr) {
				X509_add_ext(*state->cert, *state->extension, -1);
				X509_EXTENSION_free(*state->extension);
				*state->extension = nullptr;
			} else {
				*state->san_failed = true;
			}

			*state->extension = X509V3_EXT_conf_nid(nullptr, &context, NID_basic_constraints, const_cast<char*>("critical,CA:TRUE"));
			if (*state->extension != nullptr) {
				X509_add_ext(*state->cert, *state->extension, -1);
				X509_EXTENSION_free(*state->extension);
				*state->extension = nullptr;
			}

			*state->stage = stage_cert_sign;
			if (X509_sign(*state->cert, *state->key, EVP_sha256()) <= 0) {
				__leave;
			}

			*state->stage = stage_write_files;
			if (!write_pem_cstr(state->key_path, true, *state->key) || !write_pem_cstr(state->cert_path, false, *state->cert)) {
				__leave;
			}

			*state->stage = stage_ok;
			result = 0;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			result = 2;
		}

		return result;
	}

	// 0 success, 1 ordinary failure, 2 a structured exception.
	int generate_pair(const char* cert_path, const char* key_path, const char* san, int& stage,
		bool& san_failed) {
		EVP_PKEY_CTX* key_context = nullptr;
		EVP_PKEY* key = nullptr;
		X509* cert = nullptr;
		X509_EXTENSION* extension = nullptr;

		seh_generation_state state{
			cert_path,
			key_path,
			san,
			&stage,
			&san_failed,
			&key_context,
			&key,
			&cert,
			&extension,
		};

		const int result = generate_pair_seh_body(&state);

		if (extension != nullptr) {
			X509_EXTENSION_free(extension);
		}
		if (cert != nullptr) {
			X509_free(cert);
		}
		if (key != nullptr) {
			EVP_PKEY_free(key);
		}
		if (key_context != nullptr) {
			EVP_PKEY_CTX_free(key_context);
		}

		return result;
	}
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

	const auto san = build_san(hosts);
	int stage = stage_ok;
	bool san_failed = false;
	const int result = generate_pair(cert_path.c_str(), key_path.c_str(), san.c_str(), stage, san_failed);

	if (san_failed) {
		PLOGW.printf("Could not attach the subjectAltName extension");
	}

	if (result == 2) {
		PLOGF.printf("OpenSSL faulted during certificate generation at stage %d", stage);
		return false;
	}

	if (result != 0) {
		PLOGE.printf("Certificate generation failed at stage %d", stage);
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