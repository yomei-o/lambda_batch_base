// OAuth（Safie アカウント）でのログインを、どのページにも足せるようにする小さな部品。
//
//   oauthInit("#button_id", function (token, user) { ... });
//
// ボタンを押すと /api/auth/safie-auth?return=<今のページ> へ移り、
// 認可が済むと /html/oauth_done.html が sessionStorage に token を入れて
// このページへ戻ってくる。戻ってきたら（またはすでにログイン済みなら）コールバックを呼ぶ。
function oauthLoginUrl(returnPath) {
  return "/api/auth/safie-auth?return=" + encodeURIComponent(returnPath || location.pathname);
}

function oauthInit(buttonSelector, onToken) {
  var b = document.querySelector(buttonSelector);
  if (b) {
    b.addEventListener("click", function () {
      location.href = oauthLoginUrl(location.pathname);
    });
  }
  var token = sessionStorage.getItem("access_token");
  var user = sessionStorage.getItem("email") || "";
  if (token && onToken) onToken(token, user);
}

function oauthLogout() {
  sessionStorage.removeItem("access_token");
  sessionStorage.removeItem("email");
}
