/**
 * @file netdb.h
 * @brief Fake lwIP netdb header for sys_tcp host tests.
 */
#pragma once

#include "lwip/sockets.h"

struct addrinfo {
  int ai_flags;
  int ai_family;
  int ai_socktype;
  int ai_protocol;
  socklen_t ai_addrlen;
  struct sockaddr* ai_addr;
  char* ai_canonname;
  struct addrinfo* ai_next;
};

int fake_getaddrinfo(const char* node, const char* service, const struct addrinfo* hints, struct addrinfo** res);
void fake_freeaddrinfo(struct addrinfo* res);

#define getaddrinfo  fake_getaddrinfo
#define freeaddrinfo fake_freeaddrinfo
