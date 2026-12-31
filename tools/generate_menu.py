import re,json,pathlib,sys
root=pathlib.Path(__file__).resolve().parent.parent
if len(sys.argv)!=2: raise SystemExit('Usage: generate_menu.py OUTPUT')
s=(root/'src/smoothaf.c').read_text(encoding='utf8')
def parse(name):
 t=s.split('static struct menu_entry '+name+'[] =',1)[1].split('\n};',1)[0]
 matches=list(re.finditer(r'(?m)^( +)\{ \.name = "([^"]+)"',t))
 root=[]; stack=[(-1,root)]
 for i,m in enumerate(matches):
  body=t[m.end():matches[i+1].start() if i+1<len(matches) else len(t)]
  indent=len(m[1])
  while stack[-1][0]>=indent:stack.pop()
  def field(k):
   a=re.search(r'\.'+k+r'\s*=\s*([^,\n}]+)',body)
   return a[1].strip() if a else None
  item={'name':m[2]}
  if '.children =' in body:
   item['children']=parse('smoothaf_runtime_menu') if 'smoothaf_runtime_menu' in body else []
  else:
   priv=re.search(r'\.priv\s*=\s*(?:\(void \*\))?&([\w.]+)',body)
   if priv:
    item.update(key=priv[1],min=field('min') or '0',max=field('max') or '1')
    choices=re.search(r'CHOICES\(([^)]+)\)',body)
    if choices:item['choices']=re.findall(r'"([^"]*)"',choices[1])
   elif field('select'):item['action']=field('select')
   if field('update'):item['update']=field('update')
  help=re.search(r'\.help\s*=\s*"([^"]*)"',body)
  if help:item['help']=help[1]
  stack[-1][1].append(item)
  if 'children' in item:stack.append((indent,item['children']))
 return root
tree=parse('smoothaf_menu')
bounds={'SMOOTHAF_STAGE_BUDGET_MIN':1,'SMOOTHAF_STAGE_BUDGET_MAX':16,'SMOOTHAF_STAGE_EXTREME_TRAVEL_MAX':5,'SMOOTHAF_STAGE_DRIVER_MAX_STEP':3,'SMOOTHAF_VLOG_AF_MIN_EPISODE_LIMIT':1,'SMOOTHAF_VLOG_AF_MAX_COMMANDS':16,'SMOOTHAF_RECOVERY_MIN_COMMANDS':4,'SMOOTHAF_RECOVERY_MAX_COMMANDS':24,'SMOOTHAF_D1_CADENCE_MIN_MS':100,'SMOOTHAF_D1_CADENCE_MAX_MS':120,'SMOOTHAF_LOG_FIO_MAX_FILES':1000}
defaults={'smoothaf_enabled':0,'smoothaf_controller_root_selection':1,'smoothaf_movie_active_experimental':0,'smoothaf_spike_filter':1,'smoothaf_edge_assist':0,'smoothaf_operation_mode':0,'smoothaf_vlog_af_mode':0,'smoothaf_smart_max':3,'smoothaf_smart_peak':5,'smoothaf_smart_loss':15,'smoothaf_vlog_direction':0,'smoothaf_vlog_metric':0,'smoothaf_adaptive_budget':8,'smoothaf_extreme_step':5,'smoothaf_medium_step':3,'smoothaf_fine_step':2,'smoothaf_smart_far':1,'smoothaf_smart_far_budget':16,'smoothaf_smart_far_flat':2,'smoothaf_classic_min':2,'smoothaf_classic_peak':5,'smoothaf_classic_loss':15,'smoothaf_controller_selection':0,'smoothaf_vlog_step':3,'smoothaf_vlog_episode_limit':4,'smoothaf_far_focus_recovery':0,'smoothaf_far_budget':8,'smoothaf_far_flat':2,'smoothaf_monitor_interval':1,'smoothaf_post_move_settle':2,'smoothaf_ep_cooldown':0,'smoothaf_d1_cadence_ms':100,'smoothaf_direction_choice':0,'smoothaf_af_mode':0,'smoothaf_test_metric':0,'smoothaf_test_step':3,'smoothaf_test_direction':0,'smoothaf_logger_enabled':1,'smoothaf_logger_fio_enabled':0,'smoothaf_log.enabled':0,'smoothaf_logger_max_file_kb':256,'smoothaf_logger_max_files':1000,'smoothaf_overlay_enabled':0}
def fix(items):
 for x in items:
  if 'children' in x:fix(x['children'])
  if 'key' in x:
   if 'choices' in x:x['min']=0;x['max']=len(x['choices'])-1
   else:
    for k in ('min','max'):x[k]=bounds.get(x[k],int(x[k]) if x[k].isdigit() else None)
    assert x['min'] is not None and x['max'] is not None,x
   assert x['key'] in defaults,x
defaults.update(smoothaf_scan_mode=1,smoothaf_bg_use=1,smoothaf_focus_map=0,smoothaf_menu_mode=0,smoothaf_scenario=0,smoothaf_profile=0,smoothaf_lighting=0,smoothaf_debug_logging=0,smoothaf_fio_preference=0)
fix(tree)
data=json.dumps({'tree':tree,'defaults':defaults},ensure_ascii=False).replace('<','\\u003c')
template=(root/'tools/menu_template.html').read_text(encoding='utf8')
if template.count('__MENU_DATA__')!=1: raise SystemExit('Invalid template')
pathlib.Path(sys.argv[1]).write_text(template.replace('__MENU_DATA__',data),encoding='utf8')
