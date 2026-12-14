// api_hello.js（元はプリプロセッサで生成したもの）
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
// 2. hello command
//
async function onclickButton1(str)
{
 var res = await postJSON("/api/hello/v0/hello", "", null);
 //println(res);
 setTextarea("#textarea1", res);
}
function init1()
{
 createButton("#button1", onclickButton1, 0);
}
//
// 2. login command
//
async function onclickButton2()
{
 var str;
 var bear = "Bearer ";
 bear += "access_token";
 var a = new Object();
 a["hoge"] = "hogehoge";
 str = JSON.stringify(a);
 var headers = new Object();
 headers["Authorization"] = bear;
 headers["Content-Type"] = "application/json";
 var res = await postJSON("/api/hello/v0/hello2", str, headers);
 var b = JSON.parse(res);
 setTextarea("#textarea2", res);
}
function init2()
{
 createButton("#button2", onclickButton2, 0);
}
//
//
 init1();
 init2();
//
//
//
