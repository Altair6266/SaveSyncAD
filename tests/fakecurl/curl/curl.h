/* Minimal libcurl test double. Used only by test_vcurl.c, never by the app. */
#ifndef SX_FAKE_CURL_H
#define SX_FAKE_CURL_H
#include <stddef.h>
typedef long long curl_off_t;
typedef int CURLcode;
typedef struct fake_curl CURL;
struct curl_slist { char *data; struct curl_slist *next; };
struct curl_blob { void *data; size_t len; unsigned flags; };
typedef struct { const char *version, *ssl_version; int features; const char *const *protocols; } curl_version_info_data;
enum { CURLE_OK=0, CURLE_FAILED_INIT=2, CURLE_WRITE_ERROR=23, CURLE_READ_ERROR=26, CURLE_OUT_OF_MEMORY=27,
       CURLE_BAD_FUNCTION_ARGUMENT=43, CURLE_ABORTED_BY_CALLBACK=42 };
enum { CURLOPT_URL=1, CURLOPT_HTTPHEADER, CURLOPT_USERAGENT, CURLOPT_ERRORBUFFER, CURLOPT_NOSIGNAL,
       CURLOPT_FOLLOWLOCATION, CURLOPT_CONNECTTIMEOUT, CURLOPT_LOW_SPEED_LIMIT, CURLOPT_LOW_SPEED_TIME,
       CURLOPT_SSL_VERIFYPEER, CURLOPT_SSL_VERIFYHOST, CURLOPT_SSLVERSION, CURLOPT_CAINFO_BLOB, CURLOPT_CAINFO,
       CURLOPT_POST, CURLOPT_POSTFIELDSIZE_LARGE, CURLOPT_READFUNCTION, CURLOPT_READDATA, CURLOPT_POSTFIELDS,
       CURLOPT_WRITEFUNCTION, CURLOPT_WRITEDATA, CURLOPT_NOPROGRESS, CURLOPT_XFERINFOFUNCTION, CURLOPT_XFERINFODATA,
       CURLOPT_HEADERFUNCTION, CURLOPT_HEADERDATA };
enum { CURLINFO_RESPONSE_CODE=1, CURLINFO_SSL_VERIFYRESULT, CURLINFO_NUM_CONNECTS, CURLINFO_TOTAL_TIME, CURLINFO_APPCONNECT_TIME };
#define CURL_ERROR_SIZE 256
#define CURL_GLOBAL_DEFAULT 0
#define CURLVERSION_NOW 0
#define CURL_VERSION_SSL 1
#define CURL_BLOB_NOCOPY 0
#define CURL_SSLVERSION_TLSv1_2 6
CURLcode curl_global_init(long flags);
void curl_global_cleanup(void);
curl_version_info_data *curl_version_info(int version);
CURL *curl_easy_init(void);
void curl_easy_reset(CURL *h);
void curl_easy_cleanup(CURL *h);
CURLcode curl_easy_setopt(CURL *h, int option, ...);
CURLcode curl_easy_getinfo(CURL *h, int info, ...);
CURLcode curl_easy_perform(CURL *h);
const char *curl_easy_strerror(CURLcode rc);
struct curl_slist *curl_slist_append(struct curl_slist *h, const char *s);
void curl_slist_free_all(struct curl_slist *h);
#endif
