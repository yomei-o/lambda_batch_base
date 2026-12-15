# AWS に一から置く手順

README の「AWS に置くとき」に書いた土台を、何も無いアカウントから順に作る手順です。
上から順にコピーして貼れば動くように書いてあります（実際にこの順で作って動かしたときのコマンドを、
値だけ `<...>` に置き換えたものです）。確かめられなかったところには「（未確認）」と付けてあります。

できあがるもの:

```
ブラウザ / クライアント
  │ 関数 URL（認証 NONE。ログインはアプリ側）
  ▼
Lambda（C++ 版 lbb-api-cpp と Python 版 lbb-api-py。同じ API。どちらか片方だけでもよい）
  │  プライベートサブネット、/mnt/data に S3 Files
  ├──▶ DB（RDS MySQL か TiDB。テーブルは自動で作られる）
  ├──▶ S3（presigned URL でブラウザから直接 PUT / GET）
  └──▶ AWS Batch
          CPU: Fargate（lbb-fargate → lbb-queue → lbb-worker）
          GPU: EC2 g5（lbb-gpu → lbb-gpu-queue → lbb-worker-gpu）
          どちらも /mnt/data に同じ S3 Files
```

## 0. はじめに

* AWS CLI v2（`aws s3files` があるくらい新しいもの）。コマンドは bash 前提です
* **Git Bash（Windows）で打つときは `export MSYS_NO_PATHCONV=1`** を先に。しないと `/mnt/data` が
  `C:/Program Files/Git/mnt/data` に書き換えられて Lambda に断られます
* `export AWS_PAGER=""` もしておくと、出力のたびに止まりません
* 秘密の値（DB のパスワード、`APP_SECRET`、OAuth のクライアントシークレット）は、リポジトリの中に置くなら
  `*.local.*` という名前に（`.gitignore` 済み）

最初に、あとで何度も使う値を変数にしておきます。

```sh
export AWS_PAGER="" MSYS_NO_PATHCONV=1
export AWS_REGION=ap-northeast-1                 # 例。自分のリージョンに
REGION=$AWS_REGION
ACCOUNT_ID=$(aws sts get-caller-identity --query Account --output text)
BUCKET=lbb-data-$ACCOUNT_ID                      # バケット名は世界で一意なのでアカウント ID を付ける
W=$PWD/aws-work; mkdir -p $W                     # ポリシーの JSON を置く作業フォルダ
```

## 1. VPC（すでにあるなら飛ばす）

Lambda と Batch はプライベートサブネットに置きます。外（Batch の API、OAuth の認可サーバ、Docker Hub）へは NAT、
S3 へはゲートウェイエンドポイントで出ます。

```sh
VPC_ID=$(aws ec2 create-vpc --cidr-block 10.4.0.0/16 --query Vpc.VpcId --output text)
aws ec2 modify-vpc-attribute --vpc-id $VPC_ID --enable-dns-hostnames
aws ec2 modify-vpc-attribute --vpc-id $VPC_ID --enable-dns-support
PUB_A=$(aws ec2 create-subnet --vpc-id $VPC_ID --cidr-block 10.4.0.0/20   --availability-zone ${REGION}a --query Subnet.SubnetId --output text)
PUB_B=$(aws ec2 create-subnet --vpc-id $VPC_ID --cidr-block 10.4.16.0/20  --availability-zone ${REGION}c --query Subnet.SubnetId --output text)
SUBNET_A=$(aws ec2 create-subnet --vpc-id $VPC_ID --cidr-block 10.4.128.0/20 --availability-zone ${REGION}a --query Subnet.SubnetId --output text)
SUBNET_B=$(aws ec2 create-subnet --vpc-id $VPC_ID --cidr-block 10.4.144.0/20 --availability-zone ${REGION}c --query Subnet.SubnetId --output text)

IGW=$(aws ec2 create-internet-gateway --query InternetGateway.InternetGatewayId --output text)
aws ec2 attach-internet-gateway --internet-gateway-id $IGW --vpc-id $VPC_ID
RT_PUBLIC=$(aws ec2 create-route-table --vpc-id $VPC_ID --query RouteTable.RouteTableId --output text)
aws ec2 create-route --route-table-id $RT_PUBLIC --destination-cidr-block 0.0.0.0/0 --gateway-id $IGW
aws ec2 associate-route-table --route-table-id $RT_PUBLIC --subnet-id $PUB_A
aws ec2 associate-route-table --route-table-id $RT_PUBLIC --subnet-id $PUB_B

EIP=$(aws ec2 allocate-address --domain vpc --query AllocationId --output text)
NAT_ID=$(aws ec2 create-nat-gateway --subnet-id $PUB_A --allocation-id $EIP --query NatGateway.NatGatewayId --output text)
aws ec2 wait nat-gateway-available --nat-gateway-ids $NAT_ID
RT_PRIVATE=$(aws ec2 create-route-table --vpc-id $VPC_ID --query RouteTable.RouteTableId --output text)
aws ec2 associate-route-table --route-table-id $RT_PRIVATE --subnet-id $SUBNET_A
aws ec2 associate-route-table --route-table-id $RT_PRIVATE --subnet-id $SUBNET_B
# ↓ これを忘れると Lambda から Batch の API がタイムアウトする（実際に忘れた）
aws ec2 create-route --route-table-id $RT_PRIVATE --destination-cidr-block 0.0.0.0/0 --nat-gateway-id $NAT_ID

aws ec2 create-vpc-endpoint --vpc-id $VPC_ID --vpc-endpoint-type Gateway \
    --service-name com.amazonaws.$REGION.s3 --route-table-ids $RT_PRIVATE $RT_PUBLIC
```

セキュリティグループは 4 つ。Lambda と Batch は受け口なし（外向きは既定で全部可）、DB は 3306、
S3 Files のマウントターゲットは NFS の 2049 を、Lambda と Batch からだけ受けます。

```sh
mk(){ aws ec2 create-security-group --vpc-id $VPC_ID --group-name $1 --description "$2" --query GroupId --output text; }
SG_LAMBDA=$(mk lbb-lambda-sg "lbb Lambda")
SG_BATCH=$(mk lbb-batch-sg "lbb Batch jobs")
SG_DB=$(mk lbb-db-sg "lbb MySQL 3306 from Lambda/Batch")
SG_NFS=$(mk lbb-s3files-sg "lbb S3 Files mount targets 2049 from Lambda/Batch")
for s in $SG_LAMBDA $SG_BATCH; do
  aws ec2 authorize-security-group-ingress --group-id $SG_DB  --protocol tcp --port 3306 --source-group $s
  aws ec2 authorize-security-group-ingress --group-id $SG_NFS --protocol tcp --port 2049 --source-group $s
done
```

すでにある VPC を使うときは、`VPC_ID`、`SUBNET_A` / `SUBNET_B`（プライベート）、`SG_*` を変数に入れて次へ。
プライベートサブネットのルートテーブルに **NAT への既定ルート** と **S3 のゲートウェイエンドポイント** があるかは確かめてください。

## 2. IAM のロール

### 2-1. Lambda の実行ロール（lbb-lambda-role）

マネージドポリシー 3 つ（ログ、VPC、S3 Files のクライアント）と、バケットと Batch のためのインラインポリシーです。

```sh
cat > $W/lambda-trust.json <<'EOF'
{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Principal":{"Service":"lambda.amazonaws.com"},"Action":"sts:AssumeRole"}]}
EOF
cat > $W/lambda-policy.json <<EOF
{"Version":"2012-10-17","Statement":[
{"Sid":"BucketObjects","Effect":"Allow","Action":["s3:GetObject","s3:GetObjectVersion","s3:PutObject","s3:DeleteObject","s3:AbortMultipartUpload","s3:ListMultipartUploadParts"],"Resource":"arn:aws:s3:::$BUCKET/*"},
{"Sid":"BucketList","Effect":"Allow","Action":["s3:ListBucket","s3:ListBucketMultipartUploads"],"Resource":"arn:aws:s3:::$BUCKET"},
{"Sid":"Batch","Effect":"Allow","Action":["batch:SubmitJob","batch:DescribeJobs","batch:TerminateJob","batch:ListJobs","batch:TagResource"],"Resource":"*"}]}
EOF
aws iam create-role --role-name lbb-lambda-role --assume-role-policy-document file://$W/lambda-trust.json
for p in service-role/AWSLambdaBasicExecutionRole service-role/AWSLambdaVPCAccessExecutionRole AmazonS3FilesClientReadWriteAccess; do
  aws iam attach-role-policy --role-name lbb-lambda-role --policy-arn arn:aws:iam::aws:policy/$p
done
aws iam put-role-policy --role-name lbb-lambda-role --policy-name lbb-app --policy-document file://$W/lambda-policy.json
```

### 2-2. Batch のジョブのロール（lbb-batch-job-role）

ジョブ定義の `jobRoleArn` に書くロールです。S3 Files のクライアント権限と、バケットの読み取り。

```sh
cat > $W/ecs-trust.json <<'EOF'
{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Principal":{"Service":"ecs-tasks.amazonaws.com"},"Action":"sts:AssumeRole"}]}
EOF
cat > $W/batch-job-policy.json <<EOF
{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Action":["s3:GetObject","s3:GetObjectVersion","s3:ListBucket"],"Resource":["arn:aws:s3:::$BUCKET","arn:aws:s3:::$BUCKET/*"]}]}
EOF
aws iam create-role --role-name lbb-batch-job-role --assume-role-policy-document file://$W/ecs-trust.json
aws iam attach-role-policy --role-name lbb-batch-job-role --policy-arn arn:aws:iam::aws:policy/AmazonS3FilesClientReadWriteAccess
aws iam put-role-policy --role-name lbb-batch-job-role --policy-name lbb-bucket-read --policy-document file://$W/batch-job-policy.json
```

バケットの読み取りのインラインポリシーが本当に要るか（S3 Files のクライアント権限だけで足りるか）は（未確認）。
付けた状態で動いています。

### 2-3. ECS の標準ロール（無ければ）

* `ecsTaskExecutionRole`: Fargate のジョブ定義の `executionRoleArn`（イメージを取る・ログを出す）
* `ecsInstanceRole`（とその**インスタンスプロファイル**）: GPU の EC2 コンピューティング環境の `instanceRole`
* `AWSServiceRoleForBatch`: Batch のサービスリンクロール。最初にコンピューティング環境を作るときに自動でできる

動かしたアカウントでは 3 つとも前からあったので、作るコマンドは試していません（未確認）。無ければ次のように作ります。

```sh
aws iam get-role --role-name ecsTaskExecutionRole --query Role.Arn --output text || {
  aws iam create-role --role-name ecsTaskExecutionRole --assume-role-policy-document file://$W/ecs-trust.json
  aws iam attach-role-policy --role-name ecsTaskExecutionRole \
      --policy-arn arn:aws:iam::aws:policy/service-role/AmazonECSTaskExecutionRolePolicy; }

aws iam get-instance-profile --instance-profile-name ecsInstanceRole --query InstanceProfile.Arn --output text || {
  cat > $W/ec2-trust.json <<'EOF'
{"Version":"2012-10-17","Statement":[{"Effect":"Allow","Principal":{"Service":"ec2.amazonaws.com"},"Action":"sts:AssumeRole"}]}
EOF
  aws iam create-role --role-name ecsInstanceRole --assume-role-policy-document file://$W/ec2-trust.json
  aws iam attach-role-policy --role-name ecsInstanceRole \
      --policy-arn arn:aws:iam::aws:policy/service-role/AmazonEC2ContainerServiceforEC2Role
  aws iam create-instance-profile --instance-profile-name ecsInstanceRole
  aws iam add-role-to-instance-profile --instance-profile-name ecsInstanceRole --role-name ecsInstanceRole; }
```

## 3. S3 バケット

S3 Files を使うには **バージョニングが必須**。ブラウザから presigned URL で直接 PUT するので CORS で `PUT` を許し、
マルチパートの完了に要る `ETag` を見せます。バージョニングで古い版が溜まらないよう、ライフサイクルで掃除します。

```sh
aws s3api create-bucket --bucket $BUCKET --create-bucket-configuration LocationConstraint=$REGION
aws s3api put-public-access-block --bucket $BUCKET \
    --public-access-block-configuration BlockPublicAcls=true,IgnorePublicAcls=true,BlockPublicPolicy=true,RestrictPublicBuckets=true
aws s3api put-bucket-versioning --bucket $BUCKET --versioning-configuration Status=Enabled
aws s3api put-bucket-encryption --bucket $BUCKET \
    --server-side-encryption-configuration '{"Rules":[{"ApplyServerSideEncryptionByDefault":{"SSEAlgorithm":"AES256"}}]}'

cat > $W/cors.json <<'EOF'
{"CORSRules":[{"AllowedOrigins":["*"],"AllowedMethods":["PUT","GET","HEAD"],"AllowedHeaders":["*"],"ExposeHeaders":["ETag"],"MaxAgeSeconds":3000}]}
EOF
aws s3api put-bucket-cors --bucket $BUCKET --cors-configuration file://$W/cors.json

# 非現行の版は 7 日、未完了のマルチパートは 3 日で消す
cat > $W/lc.json <<'EOF'
{"Rules":[{"ID":"cleanup","Status":"Enabled","Filter":{"Prefix":""},"NoncurrentVersionExpiration":{"NoncurrentDays":7},"AbortIncompleteMultipartUpload":{"DaysAfterInitiation":3}}]}
EOF
aws s3api put-bucket-lifecycle-configuration --bucket $BUCKET --lifecycle-configuration file://$W/lc.json
```

`AllowedOrigins` は `*` にしてあります。関数 URL だけから使うなら、そのオリジンに絞ってもかまいません。

## 4. S3 Files

バケットをファイルシステムとして `/mnt/data` にマウントするためのものです。ロール → ファイルシステム →
マウントターゲット（プライベートサブネットごとに 1 つ）→ アクセスポイント（uid/gid 1000）の順に作ります。

### 4-1. S3 Files のロール（lbb-s3files-role）

```sh
cat > $W/s3files-trust.json <<EOF
{"Version":"2012-10-17","Statement":[{"Sid":"AllowS3FilesAssumeRole","Effect":"Allow","Principal":{"Service":"elasticfilesystem.amazonaws.com"},"Action":"sts:AssumeRole","Condition":{"StringEquals":{"aws:SourceAccount":"$ACCOUNT_ID"},"ArnLike":{"aws:SourceArn":"arn:aws:s3files:$REGION:$ACCOUNT_ID:file-system/*"}}}]}
EOF
cat > $W/s3files-policy.json <<EOF
{"Version":"2012-10-17","Statement":[
{"Sid":"S3BucketPermissions","Effect":"Allow","Action":["s3:ListBucket","s3:ListBucketVersions"],"Resource":"arn:aws:s3:::$BUCKET","Condition":{"StringEquals":{"aws:ResourceAccount":"$ACCOUNT_ID"}}},
{"Sid":"S3ObjectPermissions","Effect":"Allow","Action":["s3:AbortMultipartUpload","s3:DeleteObject*","s3:GetObject*","s3:List*","s3:PutObject*"],"Resource":"arn:aws:s3:::$BUCKET/*","Condition":{"StringEquals":{"aws:ResourceAccount":"$ACCOUNT_ID"}}},
{"Sid":"EventBridgeManage","Effect":"Allow","Action":["events:DeleteRule","events:DisableRule","events:EnableRule","events:PutRule","events:PutTargets","events:RemoveTargets"],"Condition":{"StringEquals":{"events:ManagedBy":"elasticfilesystem.amazonaws.com"}},"Resource":["arn:aws:events:*:*:rule/DO-NOT-DELETE-S3-Files*"]},
{"Sid":"EventBridgeRead","Effect":"Allow","Action":["events:DescribeRule","events:ListRuleNamesByTarget","events:ListRules","events:ListTargetsByRule"],"Resource":["arn:aws:events:*:*:rule/*"]}]}
EOF
aws iam create-role --role-name lbb-s3files-role --assume-role-policy-document file://$W/s3files-trust.json
aws iam put-role-policy --role-name lbb-s3files-role --policy-name lbb-s3files --policy-document file://$W/s3files-policy.json
```

### 4-2. ファイルシステム

作ったばかりのロールはすぐには使えないことがあるので、10 秒ほど待ってから。
**`--tags` は小文字の `key=` / `value=`**（ほかのサービスのように `Key=` / `Value=` と書くと ParamValidation で断られる）。

```sh
FS_ID=$(aws s3files create-file-system --bucket arn:aws:s3:::$BUCKET \
    --role-arn arn:aws:iam::$ACCOUNT_ID:role/lbb-s3files-role \
    --tags key=Name,value=lbb-s3files --accept-bucket-warning \
    --query fileSystemId --output text)
FS_ARN=arn:aws:s3files:$REGION:$ACCOUNT_ID:file-system/$FS_ID
aws s3files get-file-system --file-system-id $FS_ID --query status --output text    # available になるまで待つ
```

### 4-3. マウントターゲットとアクセスポイント

```sh
for s in $SUBNET_A $SUBNET_B; do
  aws s3files create-mount-target --file-system-id $FS_ID --subnet-id $s --security-groups $SG_NFS
done
AP_ID=$(aws s3files create-access-point --file-system-id $FS_ID \
    --posix-user '{"uid":1000,"gid":1000}' \
    --root-directory '{"path":"/","creationPermissions":{"ownerUid":1000,"ownerGid":1000,"permissions":"755"}}' \
    --tags key=Name,value=lbb-ap --query accessPointId --output text)
AP_ARN=$FS_ARN/access-point/$AP_ID

# マウントターゲットが 2 つとも available になるまで待つ（数分）
aws s3files list-mount-targets --file-system-id $FS_ID --output json | grep -E '"(mountTargetId|status)"'
```

### 4-4. `jobs/` の印（これが無いとジョブを出せない）

S3 Files のルートは root:root 0755 に見えるので、アクセスポイントのユーザ（uid 1000）は `jobs/` を作れません
（`job_submit` が `cannot write job.json` で失敗する）。S3 に **ディレクトリの印のオブジェクト `jobs/`** を、
所有者のメタデータ付きで置いておきます。

```sh
aws s3api put-object --bucket $BUCKET --key jobs/ \
    --metadata '{"file-owner":"1000","file-group":"1000","file-permissions":"0040775"}'
```

マウント先に見えるまで少し（30 秒ほど）かかります。

## 5. DB

C++ 版は `-DUSE_MYSQL=ON` でビルドするので、MySQL 互換の DB が要ります（Lambda の中では SQLite のファイルを
書ける場所がありません）。**テーブルはサーバが起動時に自動で作る** ので、空のデータベースを 1 つ用意するだけです。

### RDS for MySQL（動かしたのはこちら）

```sh
aws rds create-db-subnet-group --db-subnet-group-name lbb-db-subnets \
    --db-subnet-group-description "lbb private subnets" --subnet-ids $SUBNET_A $SUBNET_B
aws rds create-db-instance --db-instance-identifier lbb-db \
    --engine mysql --engine-version 8.4.8 --db-instance-class db.t4g.micro \
    --allocated-storage 20 --storage-type gp3 \
    --master-username <DB_USER> --master-user-password '<DB_PASSWORD>' --db-name <DB_NAME> \
    --db-subnet-group-name lbb-db-subnets --vpc-security-group-ids $SG_DB \
    --no-publicly-accessible --no-multi-az --backup-retention-period 0
aws rds wait db-instance-available --db-instance-identifier lbb-db
aws rds describe-db-instances --db-instance-identifier lbb-db --query 'DBInstances[0].Endpoint.Address' --output text
```

`--backup-retention-period 0` は試しに使う設定です。本番ではバックアップを残してください。
Lambda の環境変数は `RDS_PROXY_HOST=<エンドポイント>`、`USER_NAME`、`PASSWORD`、`DB_NAME`（ポートが 3306 以外なら `DB_PORT`）。

### TiDB（Serverless など）を使うとき（未確認）

コードは `DB_TLS=1` で TLS を要求し（C++ は `CLIENT_SSL`、Python は既定の SSL コンテキスト）、`DB_PORT` でポートを変えられます。
TiDB Cloud ならおそらく `DB_PORT=4000`、`DB_TLS=1`、エンドポイントには NAT 経由で出ることになります。
このリポジトリを TiDB で動かしたことはまだありません。

## 6. Lambda

### 6-1. zip を作る（Linux x86_64 か、そこへのクロスで）

```sh
# C++（lambda_server、lambda-adapter、batch_worker）
cmake -S cpp -B build-lambda -DCMAKE_BUILD_TYPE=Release -DUSE_MYSQL=ON \
      -DCMAKE_EXE_LINKER_FLAGS='-static-libstdc++ -static-libgcc' \
      [-DCMAKE_TOOLCHAIN_FILE=deploy/lambda/toolchain-x86_64.cmake]    # aarch64 の Linux からクロスするときだけ
cmake --build build-lambda -j

# zip 2 つと Batch 用の out/app/（batch_worker、batch_worker.py、jobs.json）
sh deploy/lambda/package.sh build-lambda <libmysqlclient.so> out
```

`package.sh` には `zip`、`python3 -m pip`（Python 版の依存を manylinux / 3.12 のホイールで取る）が要ります。

**glibc に気をつける**: C++ の Lambda は `provided.al2023`（glibc 2.34）で動くので、それより新しい glibc の
Linux でビルドした `lambda_server` は起動しません（たとえば Ubuntu 24.04 でビルドすると GLIBC_2.38 の記号を要求するはず。未確認）。
`-static-libstdc++ -static-libgcc` で C++ の標準ライブラリは中に入りますが、glibc は入りません。

* **動かしたのは**: Ubuntu 20.04（glibc 2.31）の WSL で、`g++-x86-64-linux-gnu`（9.4）を使い
  `deploy/lambda/toolchain-x86_64.cmake` で aarch64 から x86_64 へクロスしたもの。ツールチェーンファイルは
  `x86_64-linux-gnu-gcc/g++` と `/usr/x86_64-linux-gnu` を指しているだけなので、glibc の版はそのクロス環境の
  ものになります（Ubuntu 20.04 なら 2.31、22.04 なら 2.35 で AL2023 より新しい）
* x86_64 の機械なら、`amazonlinux:2023` のコンテナの中でビルドすれば glibc は確実に合います（未確認。
  `dnf install gcc-c++ cmake make zip python3-pip` などが要るはず）
* できたものが何を要求するかは `objdump -T build-lambda/lambda_server | grep -o 'GLIBC_[0-9.]*' | sort -V | tail -1`
  で確かめられます（2.34 以下なら OK）

**libmysqlclient.so（package.sh の 2 つ目の引数）**: `lambda_server` は MySQL のクライアントを実行時に
`dlopen("libmysqlclient.so")` で読み、zip の `lib/` に入れたものを `bootstrap_cpp` が `LD_LIBRARY_PATH=/var/task/lib`
で見せます。x86_64 用で、glibc 2.34 以下で動くものを 1 つ渡してください。

* MySQL 公式の el9 用 RPM（`mysql-community-libs`）から取り出せます。Docker も dnf も要りません
  （RPM は Windows の `tar`、Linux の `bsdtar` / `rpm2cpio` で開けます）:

  ```sh
  curl -O https://repo.mysql.com/yum/mysql-8.4-community/el/9/x86_64/mysql-community-libs-8.4.6-1.el9.x86_64.rpm
  mkdir mysqllib && cd mysqllib && bsdtar -xf ../mysql-community-libs-8.4.6-1.el9.x86_64.rpm   # Windows なら tar -xf
  # → usr/lib64/mysql/libmysqlclient.so.24.0.6（libmysqlclient.so.24 はそこへのリンク）
  sh deploy/lambda/package.sh <ビルドしたフォルダ> mysqllib/usr/lib64/mysql/libmysqlclient.so.24.0.6 out
  ```

  これは「名前が `libmysqlclient.so.24`、依存が `libssl.so.3` / `libcrypto.so.3` / glibc」で、動かしているものと同じ形です
  （確認済み）。ただし動かしている Lambda に入っているのは、以前の zip から抜いた 8.4.7 のもので、
  この 8.4.6 の RPM のものに入れ替えて接続したことはまだありません（未確認）
* OpenSSL 3（`libssl.so.3`）は AL2023 のランタイムにある前提で、zip には入れていません。それで接続できています
* MariaDB の Connector/C でも読めるようにしてあります（`MYSQL_OPT_RECONNECT` を使わない。`cpp/main/database.h`）。
  ただし MariaDB 版で動かしたことはありません（未確認）

### 6-2. 環境変数のファイル

Lambda の `update-function-configuration --environment` は **全部を置き換える** ので、変数は 1 つのファイルで管理します。
コードが読む変数（`python/*.py`、`cpp/main/*.h`）のうち、AWS で使うものは次のとおりです（意味は README の「環境変数」）。

```sh
cat > $W/env-cpp.local.json <<EOF
{"Variables":{
 "APP_SECRET":"<openssl rand -hex 32 の結果>",
 "ADMIN_USER":"root",
 "ADMIN_PASSWORD":"<最初の管理者のパスワード>",
 "ADMIN_ALLOWED_CIDRS":"<自分のグローバル IP>/32",
 "RDS_PROXY_HOST":"<DB のエンドポイント>",
 "USER_NAME":"<DB_USER>",
 "PASSWORD":"<DB_PASSWORD>",
 "DB_NAME":"<DB_NAME>",
 "S3_BUCKET":"$BUCKET",
 "DATA_ROOT":"/mnt/data",
 "JOB_RUNNER":"none"
}}
EOF
# Python 版は同じものに AWS_LAMBDA_EXEC_WRAPPER を足す
sed 's#"JOB_RUNNER"#"AWS_LAMBDA_EXEC_WRAPPER":"/var/task/run_python.sh",\n "JOB_RUNNER"#' $W/env-cpp.local.json > $W/env-py.local.json
```

* `JOB_RUNNER=none` は Batch を作るまでの仮です（`BATCH_JOB_QUEUE` が無いと `local` になり、Lambda の中で
  ワーカーを動かそうとするため）。7 章でキューができたら外して `BATCH_JOB_QUEUE` / `BATCH_JOB_DEFINITION` を入れます
* `ADMIN_USER` / `ADMIN_PASSWORD` は、DB にまだ管理者がいないときに 1 回だけ使われます（あとで変えても効かない）。
  未設定だと乱数のパスワードを CloudWatch Logs に出します
* 自分のグローバル IP は `curl -s https://checkip.amazonaws.com` で分かります
* ほかに使えるもの: `DB_PORT`、`DB_TLS`、`PART_SIZE_MB`、`UPLOAD_URL_EXPIRES`、`PUBLIC_BASE_URL`、
  `BATCH_JOB_QUEUE_GPU` / `BATCH_JOB_DEFINITION_GPU`（8 章）、OAuth の `SAFIE_CLIENT_ID` / `SAFIE_CLIENT_SECRET` /
  `REDIRECT_URI` / `OAUTH_SCOPE` / `OAUTH_DEFAULT_COMPANY`
* `PORT`、`HTML_DIR`、`JOBS_SPEC` は `bootstrap_cpp` / `run_python.sh` が決めるので、ここには書きません。
  `AWS_REGION` は Lambda が自分で入れます

### 6-3. 関数を作る

2 つとも x86_64、プライベートサブネット、`SG_LAMBDA`。動かした設定はメモリ 512 MB、タイムアウト 60 秒です
（アップロードの本体はブラウザから S3 へ直接行くので、Lambda は短い API だけ）。

```sh
ROLE_ARN=arn:aws:iam::$ACCOUNT_ID:role/lbb-lambda-role
mk(){ aws lambda create-function --function-name $1 --runtime $2 --handler $3 --role $ROLE_ARN \
        --zip-file fileb://out/$4 --architectures x86_64 --memory-size 512 --timeout 60 \
        --vpc-config SubnetIds=$SUBNET_A,$SUBNET_B,SecurityGroupIds=$SG_LAMBDA \
        --environment file://$W/$5 --query State --output text; }
mk lbb-api-cpp provided.al2023 bootstrap           lambda_cpp.zip env-cpp.local.json
mk lbb-api-py  python3.12      lambda_server.handler lambda_py.zip env-py.local.json
aws lambda wait function-active-v2 --function-name lbb-api-cpp
aws lambda wait function-active-v2 --function-name lbb-api-py
```

* C++ 版: `provided.al2023` は zip の `bootstrap`（= `deploy/lambda/bootstrap_cpp`）を動かします。ハンドラは使われません
* Python 版: `AWS_LAMBDA_EXEC_WRAPPER=/var/task/run_python.sh` で、本来のランタイムの代わりに uvicorn と
  `lambda-adapter` が立ちます。ハンドラの値は使われないはずです（動かしたときは `lambda_server.handler`。ほかの値は未確認）

### 6-4. S3 Files をつなぐ

マウントターゲットが available になってから。

```sh
for f in lbb-api-cpp lbb-api-py; do
  aws lambda update-function-configuration --function-name $f \
      --file-system-configs Arn=$AP_ARN,LocalMountPath=/mnt/data --query LastUpdateStatus --output text
  aws lambda wait function-updated-v2 --function-name $f
done
```

### 6-5. 関数 URL

認証は NONE（ログインはアプリの中でする）。公開のための許可を 2 つ足します。

```sh
for f in lbb-api-cpp lbb-api-py; do
  aws lambda create-function-url-config --function-name $f --auth-type NONE --query FunctionUrl --output text
  aws lambda add-permission --function-name $f --statement-id FunctionURLAllowPublicAccess \
      --action lambda:InvokeFunctionUrl --principal "*" --function-url-auth-type NONE
  aws lambda add-permission --function-name $f --statement-id FunctionURLInvokeAllowPublicAccess \
      --action lambda:InvokeFunction --principal "*" --invoked-via-function-url
done
```

確かめる:

```sh
U=https://<関数 URL のホスト>
curl -s $U/health                            # ok
curl -s $U/api/hello/v0/hello                # "hello from cpp"（Python 版は "hello from python"）を含む JSON
```

Safie アカウントでのログインを使うなら、ここで出た URL から `REDIRECT_URI=https://<関数 URL のホスト>/api/auth/safie/callback`
を決めて、`SAFIE_CLIENT_ID` / `SAFIE_CLIENT_SECRET` と一緒に環境変数のファイルに足し、`update-function-configuration --environment`
で入れ直します（リダイレクト先は認可サーバ側にも登録。関数 URL ごとに 1 つ）。

## 7. Batch（CPU、Fargate）

```sh
aws batch create-compute-environment --compute-environment-name lbb-fargate --type MANAGED --state ENABLED \
    --compute-resources "type=FARGATE,maxvCpus=8,subnets=$SUBNET_A,$SUBNET_B,securityGroupIds=$SG_BATCH"
aws batch describe-compute-environments --compute-environments lbb-fargate \
    --query 'computeEnvironments[0].[status,statusReason]' --output text     # VALID になるまで待つ
aws batch create-job-queue --job-queue-name lbb-queue --state ENABLED --priority 1 \
    --compute-environment-order order=1,computeEnvironment=lbb-fargate
```

ジョブ定義はひな形 `deploy/batch/jobdef_cpu.json`（名前は `lbb-worker`）の `<...>` を埋めて登録します。

| ひな形の `<...>` | 入れるもの |
|---|---|
| ジョブのロール | `arn:aws:iam::<ACCOUNT_ID>:role/lbb-batch-job-role` |
| `ecsTaskExecutionRole` の ARN | `arn:aws:iam::<ACCOUNT_ID>:role/ecsTaskExecutionRole` |
| S3 Files のファイルシステムの ARN | `$FS_ARN`（`arn:aws:s3files:<REGION>:<ACCOUNT_ID>:file-system/<FS_ID>`） |
| S3 Files のアクセスポイントの ARN | `$AP_ARN`（`.../file-system/<FS_ID>/access-point/<AP_ID>`） |

```sh
sed -e "s#<ジョブのロール（S3 Files のクライアント権限）の ARN>#arn:aws:iam::$ACCOUNT_ID:role/lbb-batch-job-role#" \
    -e "s#<ecsTaskExecutionRole の ARN>#arn:aws:iam::$ACCOUNT_ID:role/ecsTaskExecutionRole#" \
    -e "s#<S3 Files のファイルシステムの ARN>#$FS_ARN#" \
    -e "s#<S3 Files のアクセスポイントの ARN>#$AP_ARN#" \
    deploy/batch/jobdef_cpu.json > $W/jobdef_cpu.json
aws batch register-job-definition --cli-input-json file://$W/jobdef_cpu.json
```

このひな形のコマンドは、`_app/lpr/`（ナンバープレートのデモ）があればそれも `/tmp/lpr` にコピーします。無ければ飛ばします。

イメージは素の `python:3.12-slim`。ワーカーはマウント先の `_app/` から `/tmp` にコピーして実行権を付けて動かします
（マウント先のファイルには実行権が無いため）。`_app/` を置くのは 9 章。

キューができたら Lambda の環境変数を、`JOB_RUNNER` を消して次の 2 つを足した形にして入れ直します。

```
"BATCH_JOB_QUEUE":"lbb-queue",
"BATCH_JOB_DEFINITION":"lbb-worker"
```

```sh
for f in cpp py; do
  aws lambda update-function-configuration --function-name lbb-api-$f --environment file://$W/env-$f.local.json \
      --query LastUpdateStatus --output text
  aws lambda wait function-updated-v2 --function-name lbb-api-$f
done
```

## 8. Batch（GPU、EC2。3D マップのデモを使うときだけ）

先に Service Quotas の「Running On-Demand G and VT instances」の vCPU を確かめてください（g5.xlarge 1 台で 4）。
ひな形は `deploy/batch/` の `launch_template_gpu.json`、`compute_env_gpu.json`、`jobdef_gpu.json`。

```sh
# ディスク 100 GB（COLMAP のイメージが大きい）
aws ec2 create-launch-template --launch-template-name lbb-gpu-lt \
    --launch-template-data file://deploy/batch/launch_template_gpu.json

sed -e "s#<プライベートサブネット 1>#$SUBNET_A#" -e "s#<プライベートサブネット 2>#$SUBNET_B#" \
    -e "s#<Batch のセキュリティグループ>#$SG_BATCH#" \
    -e "s#<ecsInstanceRole のインスタンスプロファイルの ARN>#arn:aws:iam::$ACCOUNT_ID:instance-profile/ecsInstanceRole#" \
    deploy/batch/compute_env_gpu.json > $W/compute_env_gpu.json
aws batch create-compute-environment --cli-input-json file://$W/compute_env_gpu.json
aws batch describe-compute-environments --compute-environments lbb-gpu \
    --query 'computeEnvironments[0].status' --output text                   # VALID になるまで待つ
aws batch create-job-queue --job-queue-name lbb-gpu-queue --state ENABLED --priority 1 \
    --compute-environment-order order=1,computeEnvironment=lbb-gpu

sed -e "s#<ジョブのロール（S3 Files のクライアント権限）の ARN>#arn:aws:iam::$ACCOUNT_ID:role/lbb-batch-job-role#" \
    -e "s#<S3 Files のファイルシステムの ARN>#$FS_ARN#" \
    -e "s#<S3 Files のアクセスポイントの ARN>#$AP_ARN#" \
    deploy/batch/jobdef_gpu.json > $W/jobdef_gpu.json
aws batch register-job-definition --cli-input-json file://$W/jobdef_gpu.json
```

* `imageType` は `ECS_AL2023_NVIDIA`。`ECS_AL2_NVIDIA` は「Amazon Linux 2 is end-of-life」で作れません
* `minvCpus: 0` なので、ジョブが無いときは GPU のマシンは止まっています。最初のジョブは起動に数分待ちます
* イメージ `colmap/colmap` はタグを固定（Docker Hub から NAT 経由で取る）

Lambda の環境変数に足します（`jobs.json` で `"batch": "gpu"` の種類だけがこちらに出ます）。

```
"BATCH_JOB_QUEUE_GPU":"lbb-gpu-queue",
"BATCH_JOB_DEFINITION_GPU":"lbb-worker-gpu"
```

## 9. `_app/` を S3 に置く

Batch のワーカーと手順書（`jobs.json`）、解析プログラムを、S3（= `/mnt/data/_app/`）に置きます。

```sh
B=s3://$BUCKET
aws s3 cp out/app/ $B/_app/ --recursive          # batch_worker、batch_worker.py、jobs.json
aws s3 ls $B/_app/
```

デモの解析を使うなら、それぞれの道具も足します。

* ナンバープレート認識: `_app/lpr/`（`lpr_video` と `models/`）→ `docs/demo_lpr.md` の 3-1
* 3D マップ: `_app/pano3d/`（`pano_frames`、`pano2rig`、`ply2scene`、`photo2markers`、`pano3d.sh`、`pano3d_photos.sh`）
  → `docs/demo_pano3d.md` の 3-1

S3 に置いたものがマウント先に見えるまでは少しかかります。

## 10. 最初のログインと、会社・ユーザを作る

管理者（super）と admin は `ADMIN_ALLOWED_CIDRS` の範囲からしかログインできません。自分の IP を入れたか確かめてから。

**画面で**: `https://<関数 URL のホスト>/html/admin_login.html` に `ADMIN_USER` / `ADMIN_PASSWORD` で入り、
会社・メンバー設定で会社を作って、使う人の Safie アカウント（メールアドレス）をメンバーに足します。
画面で足せるメンバーはパスワードの無い（Safie でだけ入れる）ユーザです。

**Safie の OAuth を使わないとき**: パスワードで入れるユーザは `client/make_demo_user.py` で作ります。
同じ名前の会社があればそれを使います。`ADMIN_ALLOWED_CIDRS` の範囲の PC から実行してください。

```sh
python client/make_demo_user.py --base https://<関数 URL のホスト> \
    --admin-password '<ADMIN_PASSWORD>' --company <会社名> --user <ユーザ名> --password '<そのユーザのパスワード>'
```

（手元のサーバでは確かめてありますが、関数 URL に向けて実行したことはまだありません。未確認）

できたユーザで `/html/lpr/login.html` や `/html/pano3d/login.html`、Gradio の画面（README）から使えます。
2 つの関数は同じ DB を見るので、ユーザはどちらにも共通です。

## 11. あとから更新する

```sh
# 1. ビルドし直して zip と out/app/ を作る
cmake --build build-lambda -j
sh deploy/lambda/package.sh build-lambda <libmysqlclient.so> out

# 2. Lambda のコード（html/ と spec/jobs.json も zip に入っている）
aws lambda update-function-code --function-name lbb-api-cpp --zip-file fileb://out/lambda_cpp.zip --query CodeSize --output text
aws lambda update-function-code --function-name lbb-api-py  --zip-file fileb://out/lambda_py.zip  --query CodeSize --output text
aws lambda wait function-updated-v2 --function-name lbb-api-cpp
aws lambda wait function-updated-v2 --function-name lbb-api-py

# 3. Batch のワーカーと jobs.json
aws s3 cp out/app/ s3://$BUCKET/_app/ --recursive --only-show-errors
```

* `jobs.json` は Lambda の zip と `_app/` の両方にあるので、変えたら両方更新します
* ジョブ定義を変えたら `register-job-definition` をもう一度。新しい版（revision）ができ、
  `BATCH_JOB_DEFINITION` に名前だけ書いておけば最新の版が使われます
* 環境変数を変えるときは、今の値を `aws lambda get-function-configuration --function-name <関数> --query Environment`
  で取ってから足し引きして、まるごと入れ直します

## つまずきやすいところ

実際に作っていて出たものです。

* **`s3files create-file-system` の `--tags` は小文字**: `Key=Name,Value=...` は
  `Unknown parameter in tags[0]: "Key", must be one of: key, value` で断られる。`key=Name,value=...` と書く
* **`jobs/` の印が無いと `job_submit` が `cannot write job.json`**: アップロードまでは通るのでジョブで初めて気づく。
  4-4 の `put-object` を。S3 に直接 `jobs/<id>/job.json` を置いて試すときは `jobs/<id>/` にも同じメタデータが要る
  （無いとワーカーが `mkdir: cannot create directory '/mnt/data/jobs/<id>/out': Permission denied`）
* **プライベートのルートテーブルに NAT への既定ルートが無い**: Lambda から Batch の API（と OAuth）がタイムアウトする。
  S3 だけはゲートウェイエンドポイントで通るので、アップロードは動いてしまい気づきにくい
* **Git Bash で `/mnt/data` が書き換わる**: `localMountPath ... 'C:/Program Files/Git/mnt/data' failed to satisfy constraint`。
  `MSYS_NO_PATHCONV=1` を付ける
* **GPU の `imageType` に `ECS_AL2_NVIDIA`**: `Amazon Linux 2 is end-of-life` で作れない。`ECS_AL2023_NVIDIA` に
* **`job_file_url` が `not yet synced to S3 (wait about a minute)`**: マウント先に書いた結果は、書き終えて約 1 分で S3 に出る。
  故障ではないので待つ
* **Windows で clone したファイルを WSL でそのまま使う**: `deploy/lambda/*.sh` と `bootstrap_cpp` が CRLF になっていると
  sh や Lambda の bootstrap として動かない。動かしたときは `sed -i 's/\r$//' deploy/lambda/*.sh deploy/lambda/bootstrap_cpp` してから `package.sh` を回した
* **環境変数の更新は全置き換え**: `update-function-configuration --environment` に一部だけ渡すと、ほかが消える
* **ログインはユーザごとに 1 セッション**: 同じユーザで別にログインすると、前のトークンは使えなくなる
