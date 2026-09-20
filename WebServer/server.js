'use strict';

const http = require('node:http');

const HTTP_PORT = 3000;
const HTTP_HOST = '0.0.0.0';
const MAX_BODY_BYTES = 1024;

let registeredServer = null;

function normalizeRemoteAddress(address) {
  if (!address || address === '::1') {
    return '127.0.0.1';
  }

  const ipv4MappedPrefix = '::ffff:';
  if (address.toLowerCase().startsWith(ipv4MappedPrefix)) {
    return address.slice(ipv4MappedPrefix.length);
  }

  return address;
}

function sendJson(response, statusCode, value) {
  const body = JSON.stringify(value);

  response.writeHead(statusCode, {
    'Content-Type': 'application/json; charset=utf-8',
    'Content-Length': Buffer.byteLength(body),
  });
  response.end(body);
}

function handleServerRegistration(request, response) {
  let body = '';
  let bodyTooLarge = false;

  request.setEncoding('utf8');

  request.on('data', (chunk) => {
    if (bodyTooLarge) {
      return;
    }

    body += chunk;
    if (Buffer.byteLength(body) > MAX_BODY_BYTES) {
      bodyTooLarge = true;
    }
  });

  request.on('end', () => {
    if (bodyTooLarge) {
      sendJson(response, 413, { error: 'Request body is too large' });
      return;
    }

    let payload;
    try {
      payload = JSON.parse(body);
    } catch (error) {
      sendJson(response, 400, { error: 'Request body must be valid JSON' });
      return;
    }

    if (!Number.isInteger(payload.port) || payload.port < 1 || payload.port > 65535) {
      sendJson(response, 400, { error: 'port must be an integer between 1 and 65535' });
      return;
    }

    registeredServer = {
      ip: normalizeRemoteAddress(request.socket.remoteAddress),
      port: payload.port,
    };

    console.log(`[Discovery] Server registered: ${registeredServer.ip}:${registeredServer.port}`);
    sendJson(response, 201, registeredServer);
  });

  request.on('error', (error) => {
    console.error(`[Discovery] Registration request error: ${error.message}`);
    if (!response.headersSent) {
      sendJson(response, 400, { error: 'Failed to read request body' });
    }
  });
}

const server = http.createServer((request, response) => {
  let requestUrl;
  try {
    requestUrl = new URL(request.url, `http://${request.headers.host || 'localhost'}`);
  } catch (error) {
    sendJson(response, 400, { error: 'Invalid request URL' });
    return;
  }

  if (requestUrl.pathname !== '/server') {
    sendJson(response, 404, { error: 'Not found' });
    return;
  }

  if (request.method === 'POST') {
    handleServerRegistration(request, response);
    return;
  }

  if (request.method === 'GET') {
    if (!registeredServer) {
      sendJson(response, 404, { error: 'No server is registered' });
      return;
    }

    sendJson(response, 200, registeredServer);
    return;
  }

  response.setHeader('Allow', 'GET, POST');
  sendJson(response, 405, { error: 'Method not allowed' });
});

server.on('clientError', (error, socket) => {
  console.error(`[Discovery] HTTP client error: ${error.message}`);
  socket.end('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n');
});

server.listen(HTTP_PORT, HTTP_HOST, () => {
  console.log(`[Discovery] Web server listening on http://${HTTP_HOST}:${HTTP_PORT}`);
});
