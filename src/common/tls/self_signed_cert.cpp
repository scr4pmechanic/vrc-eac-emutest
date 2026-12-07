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

// TLS is the only transport, so a build without OpenSSL is a configure mistake rather
// than a supported configuration. The configure step already refuses to run without it;
// this catches a stale build tree.
#if !defined(WITH_OPENSSL) || !WITH_OPENSSL
#error "OpenSSL is required: configure with OpenSSL installed, then delete the build directory"
#endif

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

// Nothing here touches the disk. The pair lives in the bootstrapper for the life of the
// process, so every launch has its own identity and no file can go stale between a
// server and a client that were copied apart.
//
// ECDSA P-256, not RSA: the certificate only authenticates, and TLS 1.3 derives the
// traffic keys from a fresh X25519 exchange per connection regardless of what signed the
// certificate. EC keygen is also three orders of magnitude cheaper, which matters here
// because it happens before the port is bound. RSA-2048 stays as a fallback.
//
// Everything also goes through memory BIOs, never a FILE*. PEM_* on a FILE* uses
// BIO_new_fp(), which routes I/O through the UPLINK table, and that table is only filled
// when OpenSSL can resolve OPENSSL_Applink in the host executable - which it looks up
// with GetModuleHandle(NULL). Unity does not export it, so the slots stay NULL and the
// first call jumps to 0.

namespace {
	constexpr long VALIDITY_SECONDS = 60L * 60 * 24 * 3650;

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

	// Copies the whole memory BIO out. BIO_get_mem_data() gives the internal buffer and
	// its length; the string is built before the BIO is freed.
	std::string drain_bio(BIO* bio) {
		char* data = nullptr;
		const long size = BIO_get_mem_data(bio, &data);
		if (size <= 0 || data == nullptr) {
			return {};
		}
		return std::string(data, static_cast<size_t>(size));
	}

	std::string pem_of_cert(X509* cert) {
		BIO* bio = BIO_new(BIO_s_mem());
		if (bio == nullptr) {
			return {};
		}

		const bool written = PEM_write_bio_X509(bio, cert) == 1;
		const auto pem = written ? drain_bio(bio) : std::string();
		BIO_free(bio);
		return pem;
	}

	std::string pem_of_key(EVP_PKEY* key) {
		BIO* bio = BIO_new(BIO_s_mem());
		if (bio == nullptr) {
			return {};
		}

		const bool written = PEM_write_bio_PrivateKey(bio, key, nullptr, nullptr, 0, nullptr, nullptr) == 1;
		const auto pem = written ? drain_bio(bio) : std::string();
		BIO_free(bio);
		return pem;
	}

	// A random serial, positive by construction. time(nullptr) truncated to a 32-bit
	// long on Windows and produced a near-constant value.
	void set_random_serial(X509* cert) {
		unsigned char bytes[16] = {};
		if (RAND_bytes(bytes, sizeof(bytes)) != 1) {
			ASN1_INTEGER_set(X509_get_serialNumber(cert), static_cast<long>(time(nullptr)));
			return;
		}

		// Clear the top bit so the integer stays positive in DER.
		bytes[0] &= 0x7f;

		BIGNUM* serial = BN_bin2bn(bytes, sizeof(bytes), nullptr);
		if (serial == nullptr) {
			return;
		}
		BN_to_ASN1_INTEGER(serial, X509_get_serialNumber(cert));
		BN_free(serial);
	}

	// Stage numbers for the guard below. A fault or a plain failure is reported with the
	// step it happened on, so an OpenSSL-side crash names itself instead of just ending
	// the process with nothing in the log.
	enum generation_stage : int {
		stage_ok = 0,
		stage_key_context = 1,
		stage_keygen_init = 2,
		stage_key_curve = 3,
		stage_keygen_bits = 4,
		stage_keygen = 5,
		stage_cert_new = 6,
		stage_cert_fields = 7,
		stage_cert_name = 8,
		stage_cert_extensions = 9,
		stage_cert_sign = 10,
		stage_encode = 11,
	};

	// Pointers and scalars only. Nothing here may need a destructor: a function that
	// requires C++ unwinding cannot carry __try (C2712), so the std::string encoding is
	// done by the caller instead.
	struct seh_generation_state {
		int key_type;
		const char* san;
		int* stage;
		bool* san_failed;
		EVP_PKEY_CTX** key_context;
		EVP_PKEY** key;
		X509** cert;
		X509_EXTENSION** extension;
	};

	int generate_pair_seh_body(seh_generation_state* state) {
		int result = 1;

		__try {
			*state->stage = stage_key_context;
			*state->key_context = EVP_PKEY_CTX_new_id(state->key_type, nullptr);
			if (*state->key_context == nullptr) {
				__leave;
			}

			*state->stage = stage_keygen_init;
			if (EVP_PKEY_keygen_init(*state->key_context) != 1) {
				__leave;
			}

			if (state->key_type == EVP_PKEY_EC) {
				*state->stage = stage_key_curve;
				if (EVP_PKEY_CTX_set_ec_paramgen_curve_nid(*state->key_context, NID_X9_62_prime256v1) != 1) {
					__leave;
				}
			} else {
				*state->stage = stage_keygen_bits;
				if (EVP_PKEY_CTX_set_rsa_keygen_bits(*state->key_context, 2048) != 1) {
					__leave;
				}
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
			set_random_serial(*state->cert);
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
			// Zeroed: X509V3_set_ctx reads flags, and an uninitialised struct here is
			// undefined behaviour rather than a failure.
			X509V3_CTX context{};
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

			*state->stage = stage_ok;
			result = 0;
		}
		__except (EXCEPTION_EXECUTE_HANDLER) {
			result = 2;
		}

		return result;
	}

	// 0 success, 1 ordinary failure, 2 a structured exception.
	int generate_pair(const char* san, std::string& cert_pem, std::string& key_pem, int& stage,
		bool& san_failed) {
		EVP_PKEY_CTX* key_context = nullptr;
		EVP_PKEY* key = nullptr;
		X509* cert = nullptr;
		X509_EXTENSION* extension = nullptr;

		seh_generation_state state{
			EVP_PKEY_EC,
			san,
			&stage,
			&san_failed,
			&key_context,
			&key,
			&cert,
			&extension,
		};

		int result = 1;
		constexpr int types[] = { EVP_PKEY_EC, EVP_PKEY_RSA };

		for (const int type : types) {
			state.key_type = type;
			result = generate_pair_seh_body(&state);
			if (result == 0) {
				break;
			}

			// Free the partial attempt before retrying with the other key type.
			if (extension != nullptr) {
				X509_EXTENSION_free(extension);
				extension = nullptr;
			}
			if (cert != nullptr) {
				X509_free(cert);
				cert = nullptr;
			}
			if (key != nullptr) {
				EVP_PKEY_free(key);
				key = nullptr;
			}
			if (key_context != nullptr) {
				EVP_PKEY_CTX_free(key_context);
				key_context = nullptr;
			}

			if (type == EVP_PKEY_EC) {
				PLOGW.printf("EC key generation failed at stage %d, retrying with RSA", stage);
			}
		}

		// Encoding sits out here on purpose: assigning to a std::string can throw, and
		// the guarded body may not need unwinding.
		if (result == 0) {
			stage = stage_encode;
			cert_pem = pem_of_cert(cert);
			key_pem = pem_of_key(key);
			if (cert_pem.empty() || key_pem.empty()) {
				result = 1;
			} else {
				stage = stage_ok;
			}
		}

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

bool tls::generate(const std::vector<std::string>& hosts, pair& material) {
	material.cert_pem.clear();
	material.key_pem.clear();

	PLOGI.printf("Generating an ephemeral self-signed TLS certificate");

	const auto san = build_san(hosts);
	int stage = stage_ok;
	bool san_failed = false;
	const int result = generate_pair(san.c_str(), material.cert_pem, material.key_pem, stage, san_failed);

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

	if (material.cert_pem.empty() || material.key_pem.empty()) {
		PLOGE.printf("Certificate generation produced no material");
		return false;
	}

	return true;
}

void* tls::server_context(const pair& material) {
	if (material.cert_pem.empty() || material.key_pem.empty()) {
		return nullptr;
	}

	BIO* cert_bio = BIO_new_mem_buf(material.cert_pem.data(), static_cast<int>(material.cert_pem.size()));
	BIO* key_bio = BIO_new_mem_buf(material.key_pem.data(), static_cast<int>(material.key_pem.size()));
	if (cert_bio == nullptr || key_bio == nullptr) {
		BIO_free(cert_bio);
		BIO_free(key_bio);
		return nullptr;
	}

	X509* cert = PEM_read_bio_X509(cert_bio, nullptr, nullptr, nullptr);
	EVP_PKEY* key = PEM_read_bio_PrivateKey(key_bio, nullptr, nullptr, nullptr);
	BIO_free(cert_bio);
	BIO_free(key_bio);

	if (cert == nullptr || key == nullptr) {
		X509_free(cert);
		EVP_PKEY_free(key);
		return nullptr;
	}

	SSL_CTX* context = SSL_CTX_new(TLS_server_method());
	if (context != nullptr) {
		SSL_CTX_set_options(context, SSL_OP_NO_COMPRESSION);
		SSL_CTX_set_mode(context, SSL_MODE_RELEASE_BUFFERS);

#if defined(TLS1_3_VERSION)
		// 1.3 only. Every connection then keys from a fresh ECDHE exchange, so the
		// certificate never contributes to the traffic keys and forward secrecy is not
		// conditional on the cipher chosen.
		SSL_CTX_set_min_proto_version(context, TLS1_3_VERSION);
		SSL_CTX_set_ciphersuites(context,
			"TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256");
#else
		// 1.2 fallback for an OpenSSL without 1.3: ECDHE only, AEAD only.
		SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
		SSL_CTX_set_cipher_list(context, "ECDHE+AESGCM:ECDHE+CHACHA20");
#endif

#if OPENSSL_VERSION_NUMBER >= 0x10101000L
		// X25519 first, P-256 after it. Both are ephemeral; the order only picks the
		// faster of the two.
		SSL_CTX_set1_groups_list(context, "X25519:P-256");
#endif

		// verify_peer stays off: a client has no copy of an ephemeral certificate to
		// check against, and requiring one would break every launch.
		SSL_CTX_set_verify(context, SSL_VERIFY_NONE, nullptr);

		if (SSL_CTX_use_certificate(context, cert) != 1
			|| SSL_CTX_use_PrivateKey(context, key) != 1
			|| SSL_CTX_check_private_key(context) != 1) {
			SSL_CTX_free(context);
			context = nullptr;
		}
	}

	X509_free(cert);
	EVP_PKEY_free(key);
	return context;
}

std::string tls::fingerprint(const pair& material) {
	if (material.cert_pem.empty()) {
		return {};
	}
	return crypto::to_hex(crypto::sha256(material.cert_pem.data(), material.cert_pem.size()));
}

bool tls::certificate_available(const std::string&, std::string& cert_path) {
	// The pair is ephemeral, so anything on disk is from an older build. Trusting it
	// would make the client verify against a certificate the server no longer holds.
	cert_path.clear();
	return false;
}