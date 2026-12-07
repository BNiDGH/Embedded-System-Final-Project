/**
 * WearWise cloud: Google Sheets ผ่าน Apps Script Web App
 *
 * วิธีใช้
 *  1. เปิดสเปรดชีต > Extensions > Apps Script แล้ววางโค้ดนี้ทับไฟล์เดิม
 *  2. Project Settings > Script properties: ตั้ง SPREADSHEET_ID และ WEARWISE_TOKEN
 *  3. Deploy > New deployment > type: Web app
 *     - Execute as: Me
 *     - Who has access: Anyone   (ถ้าเลือก "Anyone with Google account" จะเรียกจาก Python ไม่ได้)
 *  4. คัดลอก URL ที่ลงท้ายด้วย /exec ไปใส่ .env เป็น GOOGLE_SCRIPT_URL
 *     ตั้ง GOOGLE_SCRIPT_TOKEN ใน .env ให้ตรงกับ WEARWISE_TOKEN
 *  5. แก้โค้ดแล้วต้อง Deploy เวอร์ชันใหม่ (Manage deployments > Edit > New version)
 *
 * สัญญาที่ cloud/store.py ใช้
 *  POST {"table":"raw","token":"...","row":{...}}              -> {"ok":true}
 *  POST {"table":"raw","token":"...","action":"read","limit":50} -> {"ok":true,"rows":[{...}]}
 */

var COLS = {
  raw: ['ts', 'iso', 'node_id', 'seq', 'temp', 'hum', 'gas', 'lux',
        'dist_cm', 'person', 'fan', 'servo', 'estop', 'hop_ms', 'note'],
  events: ['ts', 'iso', 'node_id', 'kind', 'text', 'notify'],
};

function json_(obj) {
  return ContentService.createTextOutput(JSON.stringify(obj))
    .setMimeType(ContentService.MimeType.JSON);
}

function sheetFor_(name) {
  if (!COLS[name]) throw new Error('ไม่รู้จักตาราง: ' + name);
  var id = PropertiesService.getScriptProperties().getProperty('SPREADSHEET_ID');
  if (!id) throw new Error('ยังไม่ได้ตั้ง SPREADSHEET_ID ใน Script properties');
  var ss = SpreadsheetApp.openById(id);
  var cols = COLS[name];
  var sh = ss.getSheetByName(name);
  if (!sh) sh = ss.insertSheet(name);
  var header = sh.getRange(1, 1, 1, cols.length).getValues()[0].join('|');
  if (header !== cols.join('|')) {
    sh.getRange(1, 1, 1, cols.length).setValues([cols]);
    sh.setFrozenRows(1);
  }
  return { sheet: sh, cols: cols };
}

function doPost(e) {
  try {
    if (!e.postData || !e.postData.contents) throw new Error('ไม่มี body');
    var body = JSON.parse(e.postData.contents);
    var token = PropertiesService.getScriptProperties().getProperty('WEARWISE_TOKEN');
    if (!token) throw new Error('ยังไม่ได้ตั้ง WEARWISE_TOKEN ใน Script properties');
    if (body.token !== token) return json_({ ok: false, error: 'unauthorized' });

    var name = body.table || 'raw';
    if (body.action === 'read') return json_({ ok: true, rows: readRows_(name, body.limit) });
    var t = sheetFor_(name);
    var row = body.row || body;
    var values = t.cols.map(function (c) {
      return row[c] === undefined || row[c] === null ? '' : row[c];
    });
    t.sheet.appendRow(values);
    return json_({ ok: true, table: name });
  } catch (err) {
    return json_({ ok: false, error: String(err) });
  }
}

function doGet() {
  return json_({ ok: false, error: 'อ่านข้อมูลผ่าน POST พร้อมโทเคน' });
}

function readRows_(name, requestedLimit) {
  var limit = Math.floor(Number(requestedLimit || 50));
  if (!isFinite(limit) || limit < 1) throw new Error('limit ต้องเป็นจำนวนเต็มบวก');
  var t = sheetFor_(name);
  var last = t.sheet.getLastRow();
  var count = Math.min(limit, last - 1);
  if (count <= 0) return [];
  var values = t.sheet.getRange(last - count + 1, 1, count, t.cols.length).getValues();
  return values.map(function (row) {
    var obj = {};
    t.cols.forEach(function (c, index) { obj[c] = row[index]; });
    return obj;
  });
}

/**
 * ลบแถวทดสอบที่ node_id = DIAG ออกจากแท็บ raw/events
 * ใช้ครั้งเดียว: เลือกฟังก์ชันนี้แล้วกด Run — ไม่ต้อง Deploy เวอร์ชันใหม่
 * (เว็บแอปที่ deploy ไว้ยังใช้โค้ดเดิม อันนี้รันจากในเอดิเตอร์เท่านั้น)
 */
function purgeDiagRows() {
  ['raw', 'events'].forEach(function (name) {
    var id = PropertiesService.getScriptProperties().getProperty('SPREADSHEET_ID');
    var ss = id ? SpreadsheetApp.openById(id) : SpreadsheetApp.getActiveSpreadsheet();
    var sh = ss.getSheetByName(name);
    if (!sh || sh.getLastRow() < 2) return;
    var idCol = COLS[name].indexOf('node_id') + 1;
    var removed = 0;
    for (var r = sh.getLastRow(); r >= 2; r--) {
      if (String(sh.getRange(r, idCol).getValue()).trim() === 'DIAG') {
        sh.deleteRow(r);
        removed++;
      }
    }
    Logger.log(name + ': ลบ ' + removed + ' แถว');
  });
}

/**
 * ลบแถวที่ซ้ำทั้งแถว (ใช้เมื่อเคยส่งซ้ำ) — เลือกฟังก์ชันนี้แล้วกด Run ครั้งเดียว
 */
function removeDuplicateRows() {
  ['raw', 'events'].forEach(function (name) {
    var sh = SpreadsheetApp.getActiveSpreadsheet().getSheetByName(name);
    if (!sh || sh.getLastRow() < 3) return;
    sh.getRange(2, 1, sh.getLastRow() - 1, sh.getLastColumn()).removeDuplicates();
  });
}
