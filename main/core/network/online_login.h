#pragma once
#include <stdbool.h>
#include "esp_http_client.h"
bool online_login_is_logged_in(void);
void online_login_restore(void);
bool online_login_saved(void);
bool online_login_logout(void);
void online_login_start(void);
void online_login_cancel(void);
int online_login_status(char *url, size_t len, int *seconds);
void online_account_info(char *out, size_t len, bool fallback);
esp_err_t online_login_attach(esp_http_client_handle_t client);
int online_qr_request(const char *key, char *out, size_t len);
