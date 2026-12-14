// api_object.js（元はプリプロセッサで生成したもの）
//
// js common
//
println = function(src)
{
 alert(src);
}
strlength = function(src)
{
 var ret = 0;
 if (src == null || src == "")return ret;
 ret = src.length;
 return ret;
}
//
// utils
//
// sample func
function sample(str)
{
 var ret = "hello";
 return ret;
}
//post
//var base_url = "http://127.0.0.1:8000";
var base_url = "";
async function postJSON(url,data,header)
{
 var result = "";
 if (base_url != "") {
  url=base_url+url;
 }
 try {
  var request = {
    method: "POST", // or 'PUT'
    headers : {
   "Content-Type": "application/json",
    },
    body : data,
  };
  if (header != null)request["headers"] = header;
  const response = await fetch(url,request);
  result = await response.text();
  //console.log("Success:", result);
 }
 catch (error) {
  //console.error("Error:", error);
 }
 return result;
}
// ui seter getter
function setTextarea(id, str)
{
 try {
  document.querySelector(id).value = str;
 }
 catch (e) {}
}
function getTextarea(id)
{
 var ret = "";
 try {
  ret = document.querySelector(id).value;
 }
 catch (e) {}
 return ret;
}
function getInputValue(id)
{
 var ret = "";
 try {
  ret = document.querySelector(id).value;
 }
 catch (e) {}
 return ret;
}
function setInputValue(id, val)
{
 var ret = "";
 try {
  document.querySelector(id).value = val;
 }
 catch (e) {}
 return ret;
}
function onclickButton(str)
{
 var ret = "onclickButton(";
 ret += str;
 ret += ")";
 println(str);
}
function createButton(str, func, param)
{
 try {
  document.querySelector(str).addEventListener('click', () => {
   func(param);
  });
 }
 catch (e) {}
}
//
// tabulator
//
var columns = null;
function setColumns(col)
{
 columns = col;
}
var tables = new Array();
function createTabulator(tag,dd,func,param)
{
 var objs = {
  data: dd,
 };
 if (columns == null) {
  objs["autoColumns"] = true;
 }
 else {
  objs["columns"] = columns;
 }
 if (func != null) {
  objs["selectableRows"] = 1;
}
 var firsttime = true;
 var table = new Tabulator(tag, objs);
 if (param != null) {
  table.on("tableBuilt", function(){
   //tables[3].selectRow(tables[3].getRows()[2]);
   table.selectRow(table.getRows()[param]);
  });
  table.on("rowSelected", function(row){
   if (firsttime == true) {
    firsttime = false;
    return;
   }
   func(row.getPosition() - 1);
  });
 }
 tables.push(table);
}
//
// main
//
var access_token = "";
//
// 1. tabulator sample
//
function init1()
{
 var td = new Array();
 td[0] = new Object();
 td[1] = new Object();
 td[2] = new Object();
 td[0]["name"] = "さまよえるオランダ人";
 td[0]["rating"] = 5;
 td[1]["name"] = "山田ちぬ";
 td[1]["rating"] = 3;
 td[2]["name"] = "ユッスー・ンドゥール";
 td[2]["rating"] = 4;
 createTabulator("#div1", td, onclickButton, 0);
}
//
// 2. hello command
//
async function onclickButton2(str)
{
 var res = await postJSON("/api/object/v0/hello", "", null);
 //println(res);
 setTextarea("#textarea2_2", res);
}
function init2()
{
 createButton("#button2", onclickButton2, 0);
}
//
// 3. login command
//
async function onclickButton3(str)
{
 var id = getInputValue("#input3_1");
 var pass = getInputValue("#input3_2");
 var a = new Object();
 a["user"] = id;
 a["password"] = pass;
 str = JSON.stringify(a);
 setTextarea("#textarea3_1", str);
 var res = await postJSON("/api/user/v0/login", str, null);
 var b = JSON.parse(res);
 setTextarea("#textarea3_2", res);
 access_token=b["access_token"];
}
function init3()
{
 setInputValue("#input3_1", "root");
 setInputValue("#input3_2", "admin");
 createButton("#button3", onclickButton3, 0);
 // Safie アカウントでのログイン（OAuth）。戻ってきたらその token を使う
 oauthInit("#button3_oauth", function (token, user) {
  access_token = token;
  setTextarea("#textarea3_2", JSON.stringify({status: "success", access_token: token, user: user, via: "oauth"}));
 });
 document.querySelector("#button3_logout").addEventListener("click", function () {
  oauthLogout();
  access_token = "";
  setTextarea("#textarea3_2", "");
 });
}
//
// 4. get user listall command
//
async function onclickButton4(str)
{
 var bear = "Bearer ";
 bear += access_token;
 var skip = getInputValue("#input4_1");
 var limit = getInputValue("#input4_2");
 var a = new Object();
 if (skip != "") {
  a["skip"] = skip;
 }
 if (limit != "") {
  a["limit"] = parseInt(limit);
 }
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 var res = await postJSON("/api/object/v0/listall", str, headers);
 var b = JSON.parse(res);
 setColumns(b["columns"]);
 createTabulator("#div4", b["object_listall"], null, null);
}
function init4()
{
 createButton("#button4", onclickButton4, 0);
}
//
// 5. get user list command
//
async function onclickButton5(str)
{
 var bear = "Bearer ";
 bear += access_token;
 var skip = getInputValue("#input5_1");
 var limit = getInputValue("#input5_2");
 var guid = getInputValue("#input5_3");
 var a = new Object();
 if (skip != "") {
  a["skip"] = skip;
 }
 if (limit != "") {
  a["limit"] = parseInt(limit);
 }
 a["guid"] = guid;
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 var res = await postJSON("/api/object/v0/list", str, headers);
 var b = JSON.parse(res);
 setColumns(b["columns"]);
 createTabulator("#div5", b["object_list"], null, null);
}
function init5()
{
 createButton("#button5", onclickButton5, 0);
}
//
// 6. add object command
//
async function onclickButton6(str)
{
 var bear = "Bearer ";
 bear += access_token;
 var guid = getInputValue("#input6_1");
 var parent_guid = getInputValue("#input6_2");
 var type = getInputValue("#select6");
 var subtype = getInputValue("#input6_3");
 var enable = getInputValue("#input6_4");
 var a = new Object();
 a["guid"] = guid;
 a["parent_guid"] = parent_guid;
 a["type"] = type;
 a["subtype"] = subtype;
 a["enable"] = enable;
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 setTextarea("#textarea6_1", str);
 var res = await postJSON("/api/object/v0/add", str, headers);
 setTextarea("#textarea6_2", res);
}
function init6()
{
 createButton("#button6", onclickButton6, 0);
}
//
// 7. delete object command
//
async function onclickButton7(str)
{
 var bear = "Bearer ";
 bear += access_token;
 var guid = getInputValue("#input7_1");
 var a = new Object();
 a["guid"] = guid;
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 setTextarea("#textarea7_1", str);
 var res = await postJSON("/api/object/v0/delete", str, headers);
 setTextarea("#textarea7_2", res);
}
function init7()
{
 createButton("#button7", onclickButton7, 0);
}
//
// 8. update object command
//
async function onclickButton8(str)
{
 var bear = "Bearer ";
 bear += access_token;
 var guid = getInputValue("#input8_1");
 var enable = getInputValue("#input8_2");
 var role = getInputValue("#input8_3");
 var name = getInputValue("#input8_4");
 var memo = getInputValue("#input8_5");
 var val0 = getInputValue("#input8_6");
 var val1 = getInputValue("#input8_7");
 var val2 = getInputValue("#input8_8");
 var val3 = getInputValue("#input8_9");
 var a = new Object();
 a["guid"] = guid;
 if (enable != "") {
  a["enable"] = enable;
 }
 if (role != "") {
  a["role"] = role;
 }
 if (name != "") {
  a["name"] = name;
 }
 if (memo != "") {
  a["memo"] = memo;
 }
 if (val0 != "") {
  a["val0"] = val0;
 }
 if (val1 != "") {
  a["val1"] = val1;
 }
 if (val2 != "") {
  a["val2"] = val2;
 }
 if (val3 != "") {
  a["val3"] = val3;
 }
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 setTextarea("#textarea8_1", str);
 var res = await postJSON("/api/object/v0/update", str, headers);
 setTextarea("#textarea8_2", res);
}
function init8()
{
 createButton("#button8", onclickButton8, 0);
}
//
// 9. change company
//
async function onclickButton9(str)
{
 var bear = "Bearer ";
 bear += access_token;
 var guid = getInputValue("#input9_1");
 var email = getInputValue("#input9_2");
 var a = new Object();
 a["guid"] = guid;
 a["user"] = email;
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 setTextarea("#textarea9_1", str);
 var res = await postJSON("/api/object/v0/changecompany", str, headers);
 setTextarea("#textarea9_2", res);
}
function init9()
{
 createButton("#button9", onclickButton9, 0);
}
//
// 10. create temp session
//
async function onclickButton10(str)
{
 var bear = "Bearer ";
 bear += access_token;
 var user = getInputValue("#input10_1");
 var a = new Object();
 a["user"] = user;
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 setTextarea("#textarea10_1", str);
 var res = await postJSON("/api/object/v0/create_temp_session", str, headers);
 setTextarea("#textarea10_2", res);
}
function init10()
{
 createButton("#button10", onclickButton10, 0);
}
//
//
 init1();
 init2();
 init3();
 init4();
 init5();
 init6();
 init7();
 init8();
 init9();
 init10();
//
//
//
