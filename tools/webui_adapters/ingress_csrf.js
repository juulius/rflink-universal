// The Builder serves these vetted assets through Home Assistant Ingress.
// Every device write carries the Builder's existing CSRF header.
const builderProxyCsrf = document.querySelector('meta[name="builder-proxy-csrf"]')?.content || '';
if (builderProxyCsrf) {
  const nativeFetch = window.fetch.bind(window);
  window.fetch = (url, options = {}) => {
    const method = String(options.method || 'GET').toUpperCase();
    if (method === 'GET' || method === 'HEAD') return nativeFetch(url, options);
    const headers = new Headers(options.headers || {});
    headers.set('X-RFLink-CSRF', builderProxyCsrf);
    return nativeFetch(url, {...options, headers});
  };
  const xhrOpen = XMLHttpRequest.prototype.open;
  XMLHttpRequest.prototype.open = function(method, ...args) {
    this._rfBuilderMethod = String(method).toUpperCase();
    return xhrOpen.call(this, method, ...args);
  };
  const xhrSend = XMLHttpRequest.prototype.send;
  XMLHttpRequest.prototype.send = function(body) {
    if (this._rfBuilderMethod === 'POST') this.setRequestHeader('X-RFLink-CSRF', builderProxyCsrf);
    return xhrSend.call(this, body);
  };
}

