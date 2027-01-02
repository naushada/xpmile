import { ComponentFixture, TestBed } from '@angular/core/testing';
import { FormBuilder } from '@angular/forms';
import { of } from 'rxjs';

import { ModifyComponent } from './modify.component';

describe('ModifyComponent', () => {
  let component: ModifyComponent;
  let fixture: ComponentFixture<ModifyComponent>;

  beforeEach(async () => {
    await TestBed.configureTestingModule({
      declarations: [ ModifyComponent ]
    })
    .compileComponents();

    fixture = TestBed.createComponent(ModifyComponent);
    component = fixture.componentInstance;
    fixture.detectChanges();
  });

  it('should create', () => {
    expect(component).toBeTruthy();
  });
});

describe('ModifyComponent saving', () => {
  const stored = {
    awbno: 'W1', altRefNo: 'A1',
    senderInformation: { accountNo: 'c1', city: 'Riyadh', state: 'Riyadh Region', country: 'Saudi Arabia' },
    shipmentInformation: { hsCode: '99', numberOfItems: 2,
      activity: [{ event: 'Document Created' }, { event: 'Picked Up' }] },
    receiverInformation: { name: 'R' }
  };
  let sent: any;
  let component: ModifyComponent;

  beforeEach(() => {
    sent = undefined;
    spyOn(window, 'alert');
    const http = {
      getShipmentByAwbNo: () => of([{ shipment: stored }]),
      updateSingleShipment: (_: string, body: unknown) => { sent = body; return of({}); }
    };
    component = new ModifyComponent(new FormBuilder(), http as any, {} as any);
    component.modifyShipmentForm.get('awbno')?.setValue('W1');
  });

  it('sends only what was changed', () => {
    component.onFetchByAwbNo();
    component.modifyShipmentForm.get('receiverInformation.name')?.setValue('Renamed');

    component.onShipmentUpdate();

    expect(sent).toEqual({ 'shipment.receiverInformation.name': 'Renamed' });
  });

  it('sends nothing before a shipment is retrieved', () => {
    component.onShipmentUpdate();

    expect(sent).toBeUndefined();
  });
});
