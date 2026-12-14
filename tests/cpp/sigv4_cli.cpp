// tests/test_sigv4.py から呼ぶ。aws_sigv4.h の結果を 1 行ずつ出す
#include <cstdio>
#include "aws_sigv4.h"

int main()
{
    aws::Credentials c{"AKIDEXAMPLE", "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY", "TOKEN/with+chars=="};
    std::string amz = "20261214T010203Z";
    std::string body = "{\"jobName\":\"j1\",\"jobQueue\":\"q\",\"jobDefinition\":\"d\"}";
    auto h1 = aws::sign_headers("POST", "batch.ap-northeast-1.amazonaws.com", "/v1/submitjob", {},
                                {{"Content-Type", "application/json"}}, body, "ap-northeast-1", "batch", c, amz);
    printf("%s\n", h1["Authorization"].c_str());
    std::string host = "bkt.s3.ap-northeast-1.amazonaws.com";
    std::string key = "/uploads/u1/" + aws::uri_encode("\xE5\x8B\x95\xE7\x94\xBB 1.mp4", false);
    auto h2 = aws::sign_headers("POST", host, key, {{"uploads", ""}}, {}, "", "ap-northeast-1", "s3", c, amz);
    printf("%s\n", h2["Authorization"].c_str());
    printf("%s\n", aws::presign_url("PUT", host, key, {{"partNumber", "3"}, {"uploadId", "abc.DEF-1~_"}},
                                    "ap-northeast-1", "s3", c, 3600, amz).c_str());
    return 0;
}
