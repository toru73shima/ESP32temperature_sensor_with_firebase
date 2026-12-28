# Firebase セットアップ手順（test-ESP32-0157）

ESP32-C3 温度モニター（`index.html` / `export.html`）向けに、Firebase プロジェクト作成から Authentication、Realtime Database、Hosting デプロイまでの手順をまとめています[cite: 1]。

## 1. Firebase プロジェクトの作成

1. Firebase コンソール（`https://console.firebase.google.com`）を開き、「プロジェクトを作成」をクリックします。
2. プロジェクト名に `test-ESP32-0157` を入力し、利用規約に同意して進みます[cite: 1]。
3. Google アナリティクスは任意です（温度モニター用途なら無効でも可）。作成後、プロジェクトが `test-ESP32-0157` になっていることを確認します[cite: 1]。

## 2. Authentication の設定（メール/パスワード認証）

1. 左メニューの「構築」→「Authentication」を開き、「始める」をクリックします[cite: 1]。
2. 「ログイン方法」タブで「メール/パスワード」を選択し、有効化して保存します[cite: 1]。
3. 「ユーザー」タブで「ユーザーを追加」をクリックし、ログイン用メールアドレス（Gmail 以外でも可）とパスワード（6文字以上）を登録します[cite: 1]。

## 3. Realtime Database の作成とルール設定

1. 左メニューの「構築」→「Realtime Database」を開き、「データベースの作成」をクリックします[cite: 1]。
2. ロケーションを選択します（例: `asia-southeast1`。作成後は変更できないため控えておきます）。
3. 最初はロックモードで作成します。
4. 「ルール」タブを開き、以下のルールを設定して「公開」します。

```{
  "rules": {
    ".read": false,
    ".write": false,
    "latest": {
      ".read": "auth != null",
      "$ch": {
        ".validate": "newData.hasChildren(['temp', 'ts']) && newData.child('temp').isNumber() && newData.child('ts').isNumber()",
        ".write": "auth != null && newData.child('temp').val() > -126 && newData.child('temp').val() < 100"
      }
    },
    "history": {
      ".read": "auth != null",
      "$ch": {
        ".indexOn": [
          "ts"
        ],
        "$ts": {
          ".validate": "newData.hasChildren(['temp', 'ts']) && newData.child('temp').isNumber() && newData.child('ts').isNumber()",
          ".write": "auth != null && (newData.val() == null || (newData.child('temp').val() > -126 && newData.child('temp').val() < 100))"
        }
      }
    },
    "config": {
      "labels": {
        ".read": "auth != null",
        ".write": "auth != null"
      }
    }
  }
}
```

## 4. Web アプリの登録と `firebaseConfig` の取得

1. 「プロジェクトの概要」横の歯車アイコン →「プロジェクトの設定」を開きます。
2. 「アプリ」欄のウェブ（`</>`）アイコンをクリックし、アプリを登録します。
3. 表示された `firebaseConfig`（`apiKey`、`authDomain`、`databaseURL`、`projectId`）を控えます。

## 5. Firebase Hosting の初期化とデプロイ

`public/index.html` と `public/export.html` を配置したディレクトリで以下を実行します。

```bash
firebase login
firebase use --add
```

1. `firebase use --add` の一覧から `test-ESP32-0157` を選択します[cite: 1]。
2. `firebase.json` の公開ディレクトリが `public` になっていることを確認します。
3. `public/index.html` と `public/export.html` の `firebaseConfig` を `test-ESP32-0157` の値に差し替えます[cite: 1]。
4. ホスティングをデプロイします。

```bash
firebase deploy --only hosting
```

## 6. 動作確認

* `https://<プロジェクトID>.web.app/` を開き、手順 2 で追加したメール/パスワードでログインできること[cite: 1]。
* `Data Export` ボタンから `export.html` へ遷移し、`Sign In` を押さずにログイン状態が引き継がれること。
* `orderByChild("ts")` による履歴取得でインデックス警告が出ないこと。
