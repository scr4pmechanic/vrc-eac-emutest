#include "self_signed_cert.h"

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

#if !defined(WITH_OPENSSL) || !WITH_OPENSSL
#error "OpenSSL is required: configure with OpenSSL installed, then delete the build directory"
#endif

#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/rand.h>
#ifndef OPENSSL_NO_RSA
#include <openssl/rsa.h>
#endif
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

// ECDSA P-256 first, RSA-2048 as a fallback. The certificate only authenticates and TLS
// 1.3 keys the traffic from a fresh X25519 exchange regardless, so EC is chosen for its
// cheap keygen. Everything goes through memory BIOs: PEM_* on a FILE* routes through the
// UPLINK table, which Unity does not fill, and the first call then jumps to 0.
//
// With EOSEMULATOR_OPENSSL_EC_ONLY the RSA fallback compiles out along with the library
// side of it; the loop below then runs one iteration.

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

	std::string drain_bio(BIO* bio) {
		char* data = nullptr;
		const long size = BIO_get_mem_data(bio, &data);
		return size > 0 && data != nullptr ? std::string(data, static_cast<size_t>(size)) : std::string();
	}

	// One writer for both object types; only the PEM entry point differs.
	template <typename T, typename Writer>
	std::string pem_of(T* object, Writer writer) {
		BIO* bio = BIO_new(BIO_s_mem());
		if (bio == nullptr) {
			return {};
		}

		const bool written = writer(bio, object) == 1;
		const auto pem = written ? drain_bio(bio) : std::string();
		BIO_free(bio);
		return pem;
	}

	std::string pem_of_key(EVP_PKEY* key) {
		return pem_of(key, [](BIO* bio, EVP_PKEY* value) {
			return PEM_write_bio_PrivateKey(bio, value, nullptr, nullptr, 0, nullptr, nullptr);
		});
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
		if (serial != nullptr) {
			BN_to_ASN1_INTEGER(serial, X509_get_serialNumber(cert));
			BN_free(serial);
		}
	}

	// A fault or a plain failure is reported with the step it happened on, so an
	// OpenSSL-side crash names itself instead of ending the process silently.
	enum generation_stage : int {
		stage_ok = 0,
		stage_key_context,
		stage_keygen_init,
		stage_key_curve,
		stage_keygen_bits,
		stage_keygen,
		stage_cert_new,
		stage_cert_fields,
		stage_cert_name,
		stage_cert_extensions,
		stage_cert_sign,
		stage_encode,
	};

	// Pointers and scalars only: a function needing C++ unwinding cannot carry __try
	// (C2712), so the std::string encoding is done by the caller.
	struct seh_generation_state {
		int key_type;
		const char* san;
		int* stage;
		bool* san_failed;
		EVP_PKEY_CTX** key_context;
		EVP_PKEY** key;
		X509** cert;
	};

	void add_extension(X509* cert, X509V3_CTX& context, const int nid, const char* value, bool& failed) {
		X509_EXTENSION* extension = X509V3_EXT_conf_nid(nullptr, &context, nid, const_cast<char*>(value));
		if (extension == nullptr) {
			failed = true;
			return;
		}
		X509_add_ext(cert, extension, -1);
		X509_EXTENSION_free(extension);
	}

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
#ifndef OPENSSL_NO_RSA
				if (EVP_PKEY_CTX_set_rsa_keygen_bits(*state->key_context, 2048) != 1) {
					__leave;
				}
#endif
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
			// Const on this OpenSSL; both uses below need a mutable pointer.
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
			// Zeroed: X509V3_set_ctx reads flags, and an uninitialised struct is UB.
			X509V3_CTX context{};
			X509V3_set_ctx_nodb(&context);
			X509V3_set_ctx(&context, *state->cert, *state->cert, nullptr, nullptr, 0);

			bool failed = false;
			add_extension(*state->cert, context, NID_subject_alt_name, state->san, failed);
			*state->san_failed = failed;
			add_extension(*state->cert, context, NID_basic_constraints, "critical,CA:TRUE", failed);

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
	int generate_pair(const char* san, std::string& cert_pem, std::string& key_pem, int& stage, bool& san_failed) {
		EVP_PKEY_CTX* key_context = nullptr;
		EVP_PKEY* key = nullptr;
		X509* cert = nullptr;

		seh_generation_state state{ EVP_PKEY_EC, san, &stage, &san_failed, &key_context, &key, &cert };

		// Without RSA in the library the fallback type does not exist, so the list is one
		// entry and the retry below never runs.
		constexpr int key_types[] = {
			EVP_PKEY_EC,
#ifndef OPENSSL_NO_RSA
			EVP_PKEY_RSA,
#endif
		};

		int result = 1;
		for (const int type : key_types) {
			state.key_type = type;
			result = generate_pair_seh_body(&state);
			if (result == 0) {
				break;
			}

			// Free the partial attempt before retrying with the other key type.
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

		// Encoding sits out here: assigning to a std::string can throw.
		if (result == 0) {
			stage = stage_encode;
			cert_pem = pem_of(cert, PEM_write_bio_X509);
			key_pem = pem_of_key(key);
			if (cert_pem.empty() || key_pem.empty()) {
				result = 1;
			} else {
				stage = stage_ok;
			}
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
		// 1.3 only: every connection then keys from a fresh ECDHE exchange.
		SSL_CTX_set_min_proto_version(context, TLS1_3_VERSION);
		SSL_CTX_set_ciphersuites(context,
			"TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256:TLS_AES_128_GCM_SHA256");
#else
		SSL_CTX_set_min_proto_version(context, TLS1_2_VERSION);
		SSL_CTX_set_cipher_list(context, "ECDHE+AESGCM:ECDHE+CHACHA20");
#endif

#if OPENSSL_VERSION_NUMBER >= 0x10101000L
		SSL_CTX_set1_groups_list(context, "X25519:P-256");
#endif

		// verify_peer stays off: a client has no copy of an ephemeral certificate.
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