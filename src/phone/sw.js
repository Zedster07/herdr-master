// Herdr Master on the phone (v0.18): a service worker for one thing only,
// showing reminder notifications (Android's Chrome shows them only from a
// service worker). It caches nothing and subscribes to no push service:
// notifications come from the open page's own 5-second poll.
'use strict';
self.addEventListener('install', () => self.skipWaiting());
self.addEventListener('activate', (e) => e.waitUntil(self.clients.claim()));
self.addEventListener('notificationclick', (e) => {
  e.notification.close();
  e.waitUntil(self.clients.matchAll({ type: 'window', includeUncontrolled: true }).then((list) => {
    for (const c of list) if ('focus' in c) return c.focus();
    return self.clients.openWindow('/');
  }));
});
