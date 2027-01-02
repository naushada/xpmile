import { ComponentFixture, TestBed } from '@angular/core/testing';

import { MainComponent } from './main.component';

describe('MainComponent', () => {
  let component: MainComponent;
  let fixture: ComponentFixture<MainComponent>;

  beforeEach(async () => {
    await TestBed.configureTestingModule({
      declarations: [ MainComponent ]
    })
    .compileComponents();

    fixture = TestBed.createComponent(MainComponent);
    component = fixture.componentInstance;
    fixture.detectChanges();
  });

  it('should create', () => {
    expect(component).toBeTruthy();
  });
});

describe('MainComponent saveProfile', () => {
  it('sends only the name and photo', () => {
    let sent: unknown;
    const component = Object.create(MainComponent.prototype) as any;
    component.loggedInUser = {
      loginCredentials: { accountCode: 'cust' },
      personalInfo: { role: 'Customer', email: 'cust@corp.test', name: 'Old' }
    };
    component.profileName = ' New ';
    component.profilePhotoBase64 = 'data:image/jpeg;base64,AA==';
    component.http = {
      updateAccountInfo: (_: string, body: unknown) => { sent = body; return { subscribe: () => {} }; }
    };

    component.saveProfile();

    expect(sent).toEqual({ personalInfo: { name: 'New', photoBase64: 'data:image/jpeg;base64,AA==' } });
  });
});
