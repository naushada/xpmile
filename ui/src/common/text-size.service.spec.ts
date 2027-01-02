import { TextSizeService } from './text-size.service';

describe('TextSizeService', () => {
  const root = () => document.documentElement.style.fontSize;

  afterEach(() => {
    localStorage.removeItem('xpmile.textSize');
    document.documentElement.style.fontSize = '';
  });

  it('leaves the size alone until one is chosen', () => {
    expect(new TextSizeService(document).current).toBe('default');
    expect(root()).toBe('');
  });

  it('applies a choice and restores it next time', () => {
    new TextSizeService(document).select('small');
    expect(root()).toBe('100%');
    document.documentElement.style.fontSize = '';
    expect(new TextSizeService(document).current).toBe('small');
    expect(root()).toBe('100%');
  });

  it('treats an unknown stored value as the default', () => {
    localStorage.setItem('xpmile.textSize', 'huge');
    expect(new TextSizeService(document).current).toBe('default');
    expect(root()).toBe('');
  });
});
