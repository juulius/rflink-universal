"""Run the trusted CI tracker script against mocked GitHub metadata."""
import json
from pathlib import Path
import subprocess
import unittest

ROOT=Path(__file__).resolve().parents[1]

class CiTrackerHeadTests(unittest.TestCase):
    def test_refreshed_head_and_superseded_failure(self):
        source=(ROOT/".github/workflows/ci_failure_tracker.yml").read_text()
        script=source.split("          script: |\n",1)[1]
        script="\n".join(line[12:] for line in script.splitlines())
        harness=r'''
const assert=require("node:assert/strict");
const AsyncFunction=Object.getPrototypeOf(async function(){}).constructor;
const track=new AsyncFunction("github","context","core",SCRIPT);
async function test({head="new",sha="new",conclusion="success",linked=false,closed=false,newer=false,cancelled=false}={}){
  const calls=[];
  const pr={number:284,state:closed?"closed":"open",head:{sha:head,repo:{full_name:"owner/repo"}}};
  const run={id:9,workflow_id:5,head_sha:sha,head_branch:"feature",run_number:10,run_attempt:1,
    conclusion,pull_requests:linked?[{number:284}]:[],html_url:"https://example.test/run"};
  const existing={number:285,state:"open",body:"<!-- rflink-ci-key:pr%3A284 -->\n<!-- rflink-ci-version:9:1 -->"};
  const rest={
    pulls:{get:async()=>({data:pr}),list:async()=>[pr]},
    repos:{getBranch:async()=>({data:{commit:{sha:head}}})},
    actions:{listWorkflowRuns:async()=>newer?[{run_number:11,run_attempt:1,conclusion:cancelled?"cancelled":"success"}]:[run],
      listJobsForWorkflowRun:async()=>[]},
    issues:{listForRepo:async()=>[existing],update:async x=>calls.push(x),create:async x=>calls.push(x)}
  };
  await track({rest,paginate:async(fn,args)=>fn(args)},
    {repo:{owner:"owner",repo:"repo"},payload:{workflow_run:run,repository:{default_branch:"main"}}},
    {info:()=>{}});
  return calls;
}
(async()=>{
  let a=await test();assert.equal(a.length,1);assert.equal(a[0].issue_number,285);assert.equal(a[0].state,"closed");
  assert.deepEqual(await test({sha:"old",conclusion:"failure",linked:true}),[]);
  assert.deepEqual(await test({conclusion:"failure",newer:true}),[]);
  assert.deepEqual(await test({conclusion:"failure",closed:true,linked:true}),[]);
  a=await test({conclusion:"failure"});assert.equal(a.length,1);assert.equal(a[0].state,"open");
  a=await test({conclusion:"failure",newer:true,cancelled:true});assert.equal(a.length,1);
})().catch(e=>{console.error(e);process.exit(1);});
'''
        subprocess.run(["node","-e","const SCRIPT="+json.dumps(script)+";\n"+harness],check=True)
if __name__=="__main__":
    unittest.main()
