#include "AccessKeyFetcher.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "BellLogger.h"
#include "BellUtils.h"
#include "CSpotContext.h"
#include "HTTPClient.h"
#include "Logger.h"
#include "NanoPBExtensions.h"
#include "NanoPBHelper.h"
#include "TimeProvider.h"
#include "protobuf/login5.pb.h"

using namespace cspot;

// Official Spotify client_id used by feelfreelinux/cspot login5 flow.
static std::string LOGIN5_CLIENT_ID = "65b708073fc0480ea92a077233ca87bd";

AccessKeyFetcher::AccessKeyFetcher(std::shared_ptr<cspot::Context> ctx)
    : ctx(ctx) {}

bool AccessKeyFetcher::isExpired() {
  const long long int now = (long long int)ctx->timeProvider->getSyncedTimestamp();
  if (accessKey.empty()) {
    return now >= nextRetryAtMs;
  }

  if (now > expiresAt) {
    return true;
  }

  return false;
}

std::string AccessKeyFetcher::getAccessKey() {
  if (!isExpired()) {
    return accessKey;
  }

  updateAccessKey();
  return accessKey;
}

void AccessKeyFetcher::updateAccessKey() {
  if (keyPending) {
    return;
  }

  keyPending = true;

  LoginRequest loginRequest = LoginRequest_init_zero;
  LoginResponse loginResponse = LoginResponse_init_zero;

  loginRequest.client_info.client_id.funcs.encode = &bell::nanopb::encodeString;
  loginRequest.client_info.client_id.arg = &LOGIN5_CLIENT_ID;

  loginRequest.client_info.device_id.funcs.encode = &bell::nanopb::encodeString;
  loginRequest.client_info.device_id.arg = &ctx->config.deviceId;

  loginRequest.which_login_method = LoginRequest_stored_credential_tag;
  loginRequest.login_method.stored_credential.username.funcs.encode =
      &bell::nanopb::encodeString;
  loginRequest.login_method.stored_credential.username.arg =
      &ctx->config.username;
  loginRequest.login_method.stored_credential.data.funcs.encode =
      &bell::nanopb::encodeVector;
  loginRequest.login_method.stored_credential.data.arg = &ctx->config.authData;

  int retryCount = 3;
  bool success = false;
  bool authRejected = false;

  do {
    try {
      auto encodedRequest = pbEncode(LoginRequest_fields, &loginRequest);
      CSPOT_LOG(info, "Fetching login5 access token (req=%u B)...",
                (unsigned)encodedRequest.size());

      auto response = bell::HTTPClient::post(
          "https://login5.spotify.com/v3/login",
          {{"Content-Type", "application/x-protobuf"}}, encodedRequest);

      if (response) {
        auto responseBytes = response->bytes();
        loginResponse = LoginResponse_init_zero;
        pbDecode(loginResponse, LoginResponse_fields, responseBytes);

        if (loginResponse.which_response == LoginResponse_ok_tag &&
            loginResponse.response.ok.access_token != nullptr) {
          accessKey = std::string(loginResponse.response.ok.access_token);
          int expiresIn = 1800;
          if (loginResponse.response.ok.has_access_token_expires_in &&
              loginResponse.response.ok.access_token_expires_in > 0) {
            expiresIn = loginResponse.response.ok.access_token_expires_in / 2;
          }
          this->expiresAt =
              ctx->timeProvider->getSyncedTimestamp() + (uint64_t)expiresIn * 1000ULL;
          this->nextRetryAtMs = 0;
          CSPOT_LOG(info, "Access token fetched via login5 (len=%u, ttl=%ds)",
                    (unsigned)accessKey.size(), expiresIn);
          success = true;
        } else if (loginResponse.which_response == LoginResponse_error_tag) {
          CSPOT_LOG(error, "login5 auth error=%d (bytes=%u, user='%s', authLen=%u, dev=%s)",
                    (int)loginResponse.response.error,
                    (unsigned)responseBytes.size(),
                    ctx->config.username.c_str(),
                    (unsigned)ctx->config.authData.size(),
                    ctx->config.deviceId.c_str());
          if (loginResponse.response.error == LoginError_INVALID_CREDENTIALS) {
            authRejected = true;
          }
        } else {
          CSPOT_LOG(error, "login5 unexpected response tag=%d (bytes=%u)",
                    (int)loginResponse.which_response,
                    (unsigned)responseBytes.size());
        }
        pb_release(LoginResponse_fields, &loginResponse);
      } else {
        CSPOT_LOG(error, "login5 HTTP POST returned null");
      }
    } catch (const std::exception& e) {
      CSPOT_LOG(error, "login5 exception: %s", e.what());
      pb_release(LoginResponse_fields, &loginResponse);
    } catch (...) {
      CSPOT_LOG(error, "login5 unknown exception");
      pb_release(LoginResponse_fields, &loginResponse);
    }

    if (authRejected) {
      break;
    }
    if (!success && retryCount > 0) {
      BELL_SLEEP_MS(500);
    }
    retryCount--;
  } while (retryCount >= 0 && !success);

  if (!success) {
    this->nextRetryAtMs =
        (long long int)ctx->timeProvider->getSyncedTimestamp() +
        (authRejected ? 30000LL : 5000LL);
  }

  keyPending = false;
}
