import { Component, OnDestroy, OnInit } from '@angular/core';
import { FormBuilder, FormGroup } from '@angular/forms';
import { Account } from 'src/common/app-globals';
import { HttpsvcService } from 'src/common/httpsvc.service';
import { PubsubsvcService } from 'src/common/pubsubsvc.service';
import { SubSink } from 'subsink';

// The parts of a shipment this screen edits. Tracking history, HS code and
// anything else it does not show stay as they are stored.
const SECTIONS = ['senderInformation', 'shipmentInformation', 'receiverInformation'];

@Component({
  selector: 'app-modify',
  templateUrl: './modify.component.html',
  styleUrls: ['./modify.component.scss']
})
export class ModifyComponent implements OnInit, OnDestroy {

  modifyShipmentForm: FormGroup;
  loggedInUser?: Account;

  private subsink = new SubSink();

  // The form as it was filled from the retrieved shipment.
  private loaded?: any;

  constructor(
    private fb: FormBuilder,
    private http: HttpsvcService,
    private subject: PubsubsvcService
  ) {
    this.modifyShipmentForm = this.buildForm();
  }

  ngOnInit(): void {
    this.subsink.add(
      this.subject.onAccount.subscribe((rsp) => { this.loggedInUser = rsp; })
    );
  }

  ngOnDestroy(): void {
    this.subsink.unsubscribe();
  }

  onFetchByAwbNo(): void {
    const awbNo = this.modifyShipmentForm.get('awbno')?.value;
    if (!awbNo) return;
    this.loaded = undefined;
    this.subsink.add(
      this.http.getShipmentByAwbNo(awbNo).subscribe({
        next: (rsp: any) => { this.load(rsp[0].shipment); }
      })
    );
  }

  onFetchByAltRefNo(): void {
    const altRefNo = this.modifyShipmentForm.get('altRefNo')?.value;
    if (!altRefNo) return;
    this.loaded = undefined;
    this.subsink.add(
      this.http.getShipmentsByAltRefNo([altRefNo]).subscribe({
        next: (rsp: any) => { this.load(rsp[0].shipment); }
      })
    );
  }

  onShipmentUpdate(): void {
    const awbNo = this.modifyShipmentForm.get('awbno')?.value;
    if (!this.loaded || this.loaded.awbno !== awbNo) {
      alert('Retrieve the shipment first.');
      return;
    }
    const current = this.modifyShipmentForm.getRawValue();
    const changes = this.changes(this.loaded, current);
    if (!Object.keys(changes).length) {
      alert('Nothing has been changed.');
      return;
    }
    this.subsink.add(
      this.http.updateSingleShipment(awbNo, changes as any).subscribe({
        next:  () => { this.loaded = current; alert('Shipment updated successfully.'); },
        error: () => alert('Shipment update failed.')
      })
    );
  }

  private load(shipment: any): void {
    // Nothing of the shipment shown before may stay behind.
    this.modifyShipmentForm.reset(this.buildForm().getRawValue());
    this.modifyShipmentForm.patchValue(shipment);
    // The location picker clears what is below a value that is set, so these
    // go in from the country down.
    for (const section of ['senderInformation', 'receiverInformation']) {
      for (const field of ['country', 'state', 'city']) {
        this.modifyShipmentForm.get(`${section}.${field}`)?.setValue(shipment[section]?.[field] ?? '');
      }
    }
    this.loaded = this.modifyShipmentForm.getRawValue();
  }

  /** The fields that differ, named by their path in the stored record. */
  private changes(before: any, after: any): { [path: string]: unknown } {
    const changed: { [path: string]: unknown } = {};
    if (after.altRefNo !== before.altRefNo) changed['shipment.altRefNo'] = after.altRefNo;
    for (const section of SECTIONS) {
      for (const [field, value] of Object.entries(after[section])) {
        if (field !== 'activity' && value !== before[section][field]) {
          changed[`shipment.${section}.${field}`] = value;
        }
      }
    }
    return changed;
  }

  private buildForm(): FormGroup {
    return this.fb.group({
      isAutoGenerate: true,
      awbno:          '',
      altRefNo:       '',

      senderInformation: this.fb.group({
        accountNo:      '',
        referenceNo:    '',
        name:           '',
        companyName:    '',
        country:        '',
        city:           '',
        state:          '',
        address:        '',
        postalCode:     '',
        contact:        '',
        phoneNumber:    '',
        email:          '',
        receivingTaxId: ''
      }),

      shipmentInformation: this.fb.group({
        activity: this.fb.array([
          this.fb.group({
            date: '', event: '', time: '', notes: '', driver: '', updatedBy: '', eventLocation: ''
          })
        ]),
        skuNo:            '',
        service:          '',
        numberOfItems:    '',
        goodsDescription: '',
        goodsValue:       '',
        customsValue:     '',
        codAmount:        '',
        vat:              '',
        currency:         '',
        weight:           '',
        weightUnits:      '',
        cubicWeight:      '',
        createdOn:        '',
        createdBy:        ''
      }),

      receiverInformation: this.fb.group({
        name:       '',
        country:    '',
        city:       '',
        state:      '',
        postalCode: '',
        contact:    '',
        address:    '',
        phone:      '',
        email:      ''
      })
    });
  }
}
