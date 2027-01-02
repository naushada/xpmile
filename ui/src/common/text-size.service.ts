import { DOCUMENT } from '@angular/common';
import { Inject, Injectable } from '@angular/core';

export interface TextSize {
  id: string;
  label: string;
  /** Root font size; empty leaves Clarity's own (125%). */
  root: string;
}

const STORAGE_KEY = 'xpmile.textSize';

/**
 * The UI is sized in rem, so the root font size scales all of it. The choice
 * is kept in this browser.
 */
@Injectable({ providedIn: 'root' })
export class TextSizeService {
  readonly sizes: TextSize[] = [
    { id: 'small',   label: 'Small',   root: '100%' },
    { id: 'medium',  label: 'Medium',  root: '112.5%' },
    { id: 'default', label: 'Default', root: '' },
    { id: 'large',   label: 'Large',   root: '137.5%' }
  ];

  current = 'default';

  constructor(@Inject(DOCUMENT) private document: Document) {
    this.apply(this.stored());
  }

  /** An unknown id means the default. */
  select(id: string | null): void {
    this.apply(id);
    try {
      localStorage.setItem(STORAGE_KEY, this.current);
    } catch {
      // storage is off: the choice lasts until the page is reloaded
    }
  }

  private apply(id: string | null): void {
    const size = this.sizes.find(s => s.id === id) ?? this.sizes.find(s => s.id === 'default')!;
    this.current = size.id;
    // an inline style wins over Clarity's rule; empty removes it
    this.document.documentElement.style.fontSize = size.root;
  }

  private stored(): string | null {
    try {
      return localStorage.getItem(STORAGE_KEY);
    } catch {
      return null;
    }
  }
}
