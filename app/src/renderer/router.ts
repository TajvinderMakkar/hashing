// Minimal hash router: #/route/param?query
import { useEffect, useState } from 'react';

export interface Route {
  name: string;
  param?: string;
  query: URLSearchParams;
}

export function parseHash(hash: string): Route {
  const raw = hash.replace(/^#\/?/, '');
  const [path, qs] = raw.split('?');
  const [name, param] = (path || 'dashboard').split('/');
  return { name: name || 'dashboard', param: param ? decodeURIComponent(param) : undefined, query: new URLSearchParams(qs ?? '') };
}

export function useRoute(): Route {
  const [route, setRoute] = useState(() => parseHash(location.hash));
  useEffect(() => {
    const h = () => setRoute(parseHash(location.hash));
    window.addEventListener('hashchange', h);
    return () => window.removeEventListener('hashchange', h);
  }, []);
  return route;
}

export function href(name: string, param?: string | number, query?: Record<string, string>): string {
  let h = `#/${name}`;
  if (param !== undefined) h += `/${encodeURIComponent(String(param))}`;
  if (query && Object.keys(query).length) h += `?${new URLSearchParams(query).toString()}`;
  return h;
}

export function navigate(name: string, param?: string | number, query?: Record<string, string>): void {
  location.hash = href(name, param, query);
}
