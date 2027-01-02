import { Component, OnDestroy, OnInit } from '@angular/core';
import { TextSizeService } from 'src/common/text-size.service';

@Component({
  selector: 'app-root',
  templateUrl: './app.component.html',
  styleUrls: ['./app.component.scss']
})
export class AppComponent implements OnInit, OnDestroy {
  title = 'webui';

  // injected so the saved text size applies on every page, login included
  constructor(_textSize: TextSizeService) {

  }
  ngOnInit(): void {
    // Routing is handled by the router: the '' route redirects to /main and
    // SsoAuthGuard bounces an unauthenticated visitor to /login.
  }

  ngOnDestroy(): void {
      
  }
}
