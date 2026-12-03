#pragma once
/**
 * Bounded HTTP body read.
 *
 * HTTPClient::getString() with a known Content-Length loops in
 * writeToStreamDataBlock() for as long as the socket stays ESTABLISHED:
 * readBytes() returns 0 on timeout, the remaining length is not reduced, and
 * the loop repeats. A peer that stops sending after the headers therefore holds
 * the caller (and the network_mutex it runs under) forever. This reads the same
 * body with a wall-clock budget and a no-progress limit instead.
 */
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>

// Reads the response body of `http` (headers already received).
//  - Content-Length known and > 0: reads exactly that many bytes, giving up when
//    `budgetMs` of wall clock has passed or `stallMs` has passed without a byte.
//    Returns the body only if it arrived whole, otherwise an empty String.
//  - Content-Length above `maxBytes`: reads nothing, returns an empty String.
//  - Content-Length unknown (chunked): falls back to http.getString() unchanged.
String netBodyBounded(HTTPClient& http, uint32_t budgetMs, uint32_t stallMs, size_t maxBytes);
