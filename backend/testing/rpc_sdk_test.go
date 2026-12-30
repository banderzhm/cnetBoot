package rpc

import (
	"context"
	"os"
	"testing"
	"time"

	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials/insecure"
	"google.golang.org/protobuf/proto"
)

func TestExchange(t *testing.T) {
	request := &GetUserAuthorizationRequest{Id: proto.String("42")}
	b, err := proto.Marshal(request)
	if err != nil {
		t.Fatal(err)
	}
	var recovered GetUserAuthorizationRequest
	if err := proto.Unmarshal(b, &recovered); err != nil || recovered.GetId() != "42" {
		t.Fatal("path argument round trip")
	}
	if os.Getenv("CNETBOOT_LOOPBACK") != "1" {
		return
	}
	channel, err := grpc.NewClient("127.0.0.1:8080", grpc.WithTransportCredentials(insecure.NewCredentials()))
	if err != nil {
		t.Fatal(err)
	}
	defer channel.Close()
	ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
	defer cancel()
	if _, err := NewAiServiceClient(channel).ListLlmProviders(ctx, &Empty{}); err != nil {
		t.Fatal(err)
	}
}
