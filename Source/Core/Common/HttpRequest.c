/* Copyright 2017 Dolphin Emulator Project
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "Common/HttpRequest.h"

#include <stdlib.h>
#include <string.h>

#include <net/net_http.h>

#include "Common/HttpService.h"
#include "Common/Logging/LogC.h"

#define MULTIFORM_BOUNDARY "------------------------dolphinemuwc24"

void common_http_request_init(common_http_request_t *request, int timeout_ms)
{
   memset(request, 0, sizeof(*request));
   request->timeout_ms = timeout_ms;
}

void common_http_request_free(common_http_request_t *request)
{
   free(request->headers);
   free(request->body);
   request->headers       = NULL;
   request->body          = NULL;
   request->body_size     = 0;
   request->body_capacity = 0;
}

const char *common_http_request_header_value(const common_http_request_t *request,
      const char *name)
{
   return request->headers ? net_http_header_value(request->headers, name) : NULL;
}

static bool append_body(void *userdata, const void *data, size_t len)
{
   common_http_request_t *request = (common_http_request_t*)userdata;
   if (request->body_size + len > request->body_capacity)
   {
      size_t capacity = request->body_capacity ? request->body_capacity : 4096;
      uint8_t *grown;
      while (capacity < request->body_size + len)
         capacity *= 2;
      grown = (uint8_t*)realloc(request->body, capacity);
      if (!grown)
         return false;
      request->body          = grown;
      request->body_capacity = capacity;
   }
   memcpy(request->body + request->body_size, data, len);
   request->body_size += len;
   return true;
}

static bool fetch(common_http_request_t *request, const char *url, const char *method,
      const char *content_type, const void *body, size_t body_len)
{
   http_job_t job;
   request->body_size = 0;
   memset(&job, 0, sizeof(job));
   job.url              = url;
   job.method           = method;
   job.content_type     = content_type;
   job.body             = body;
   job.body_len         = body_len;
   job.sink             = append_body;
   job.sink_userdata    = request;
   job.timeout_ms       = request->timeout_ms;
   job.follow_redirects = request->follow_redirects;
   http_service_run(&job);

   free(request->headers);
   request->headers            = job.headers;
   request->last_response_code = job.status < 0 ? 0 : job.status;
   if (job.status != 200)
   {
      if (job.status < 0)
         common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__, "Failed to %s %s",
               method, url);
      else
         common_log(COMMON_LOG_LERROR, COMMON_LOG_COMMON, __FILE__, __LINE__,
               "Failed to %s %s: server replied with code %d", method, url, job.status);
      return false;
   }
   return true;
}

bool common_http_request_get(common_http_request_t *request, const char *url)
{
   return fetch(request, url, "GET", NULL, NULL, 0);
}

bool common_http_request_post(common_http_request_t *request, const char *url,
      const char *payload, size_t payload_size)
{
   return fetch(request, url, "POST", "application/x-www-form-urlencoded", payload,
         payload_size);
}

bool common_http_request_post_multiform(common_http_request_t *request, const char *url,
      const common_http_multiform_t *multiform, size_t multiform_count)
{
   static const char part_head[] =
         "--" MULTIFORM_BOUNDARY "\r\nContent-Disposition: form-data; name=\"";
   static const char part_name_end[] = "\"\r\n\r\n";
   static const char tail[]          = "--" MULTIFORM_BOUNDARY "--\r\n";
   size_t size                       = sizeof(tail) - 1;
   size_t i;
   char *body;
   char *out;
   bool result;
   for (i = 0; i < multiform_count; i++)
      size += sizeof(part_head) - 1 + strlen(multiform[i].name) + sizeof(part_name_end) - 1 +
            multiform[i].data_size + 2;

   body = (char*)malloc(size);
   if (!body)
      return false;
   out = body;
   for (i = 0; i < multiform_count; i++)
   {
      const size_t name_size = strlen(multiform[i].name);
      memcpy(out, part_head, sizeof(part_head) - 1);
      out += sizeof(part_head) - 1;
      memcpy(out, multiform[i].name, name_size);
      out += name_size;
      memcpy(out, part_name_end, sizeof(part_name_end) - 1);
      out += sizeof(part_name_end) - 1;
      if (multiform[i].data_size)
         memcpy(out, multiform[i].data, multiform[i].data_size);
      out += multiform[i].data_size;
      *out++ = '\r';
      *out++ = '\n';
   }
   memcpy(out, tail, sizeof(tail) - 1);

   result = fetch(request, url, "POST", "multipart/form-data; boundary=" MULTIFORM_BOUNDARY, body,
         size);
   free(body);
   return result;
}
