// Ingress downloads must use the real server attachment: on embedded mobile
// browsers a programmatic Blob URL can lose its requested filename and become
// a UUID.csv. Observe the same stream using Builder's read-only status route.
let csvExportRunning=false;
let csvExportHideTimer=null;
function exportFullCsv(event){
  if(csvExportRunning){event.preventDefault();return;}
  csvExportRunning=true;
  if(csvExportHideTimer!==null){clearTimeout(csvExportHideTimer);csvExportHideTimer=null;}
  const link=$('log-export'),box=$('log-export-progress');
  const meter=$('log-export-meter'),label=$('log-export-percent');
  const state=$('log-export-state'),feedback=$('log-export-feedback');
  // Each click gets a fresh, non-secret token so an older completed download
  // cannot make a new transfer appear finished.
  const data=new Uint8Array(12);
  if(window.crypto&&window.crypto.getRandomValues)window.crypto.getRandomValues(data);
  else for(let i=0;i<data.length;i++)data[i]=Math.floor(Math.random()*256);
  const token=Array.from(data,v=>v.toString(16).padStart(2,'0')).join('');
  const downloadUrl=new URL(link.href,window.location.href);
  downloadUrl.searchParams.set('export_id',token);
  if(lastStatus?.rx_capture_export_v2===true&&$('log-universal-format').checked)downloadUrl.searchParams.set('rx_schema','2');
  else downloadUrl.searchParams.delete('rx_schema');
  link.href=downloadUrl.href;
  const statusUrl=new URL('api/logs/export-status',window.location.href);
  statusUrl.searchParams.set('export_id',token);
  link.classList.add('busy');link.setAttribute('aria-disabled','true');
  box.hidden=false;meter.removeAttribute('value');
  label.textContent='—';state.textContent='CSV ophalen…';
  feedback.textContent='De Builder verstuurt de CSV met de oorspronkelijke bestandsnaam.';
  auditUi('log_export');
  const started=Date.now();
  const finish=(ok,message)=>{
    csvExportRunning=false;
    link.classList.remove('busy');link.removeAttribute('aria-disabled');
    if(ok){
      meter.value=100;label.textContent='100%';
      state.textContent='CSV-overdracht voltooid';
      feedback.textContent=message;
      csvExportHideTimer=setTimeout(()=>{box.hidden=true;csvExportHideTimer=null;},5000);
    }else{
      meter.removeAttribute('value');label.textContent='Mislukt';
      state.textContent='CSV-overdracht mislukt';feedback.textContent=message;
    }
  };
  const poll=async()=>{
    if(!csvExportRunning)return;
    try{
      const response=await fetch(statusUrl.href,{cache:'no-store'});
      if(!response.ok)throw new Error('Voortgang HTTP '+response.status);
      const progress=await response.json();
      const received=Number(progress.bytes)||0;
      const completed=Number(progress.events)||0;
      const estimate=Number(progress.estimate)||0;
      if(progress.state==='done'){
        finish(true,bytes(received)+' via Home Assistant doorgestuurd. Controleer je downloads.');
        return;
      }
      if(progress.state==='failed'){
        const explanations={
          upstream_busy:'Er loopt al een CSV-export op RFLink. Probeer opnieuw zodra die klaar is.',
          device_offline:'De Builder ziet RFLink tijdelijk offline. Controleer de verbinding.',
          upstream_unavailable:'RFLink kon de CSV niet beschikbaar stellen aan de Builder.',
          upstream_timeout:'RFLink reageerde tijdens het ophalen te langzaam of viel tijdelijk weg.',
          upstream_incomplete:'De CSV werd niet volledig ontvangen van RFLink.',
          size_limit:'De CSV overschrijdt de veilige exportlimiet van 96 MiB.',
          client_disconnected:'De verbinding met Home Assistant of je browser werd onderbroken.',
          downstream_disconnected:'Het versturen naar Home Assistant of de browser is afgebroken.',
          proxy_io:'De Builder kon de CSV niet verwerken. Controleer de add-on-log.'
        };
        finish(false,explanations[progress.error]||
          'De overdracht is afgebroken. Controleer de Builder-add-on-log en probeer opnieuw.');
        return;
      }
      if(progress.state==='preparing'||progress.state==='starting'){
        state.textContent='RFLink CSV ophalen…';
        if(estimate>0){
          const pct=Math.min(89,Math.max(0,Math.floor(completed/estimate*89)));
          meter.value=pct;label.textContent='≈'+pct+'%';
        }
        feedback.textContent=bytes(received)+' ontvangen van RFLink · '+fmt(completed)+
          (estimate?' / ca. '+fmt(estimate):'')+
          ' logregels · tijdelijke overdracht, geen permanente opslag.';
      }
      if(progress.state==='streaming'){
        state.textContent='CSV naar je browser versturen…';
        const sent=Number(progress.sent)||0;
        const total=Number(progress.total)||0;
        if(total>0){
          const pct=Math.min(99,90+Math.floor(sent/total*9));
          meter.value=pct;label.textContent='≈'+pct+'%';
        }
        feedback.textContent=bytes(sent)+' / '+bytes(total)+
          ' naar Home Assistant doorgestuurd · bekende bestandsgrootte.';
      }
    }catch(error){
      // A short Home Assistant network hiccup need not fail the download.
      if(Date.now()-started>180000){
        finish(false,'Voortgang niet bereikbaar. Controleer of het bestand is gedownload.');
        return;
      }
    }
    if(Date.now()-started>180000){
      finish(false,'Downloadstatus verlopen. Controleer je downloads.');
      return;
    }
    setTimeout(poll,400);
  };
  // This click intentionally leaves the native anchor default action intact.
  // Content-Disposition from the Builder controls the filename; no Blob URL
  // or second copy of the CSV is generated by JavaScript.
  setTimeout(poll,250);
}
